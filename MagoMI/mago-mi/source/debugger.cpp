#include "debugger.h"
#include "cmdline.h"
#include "../../DebugEngine/Exec/Log.h"
#include <algorithm>

void InitDebug()
{
	int f = _CrtSetDbgFlag(_CRTDBG_REPORT_FLAG);
	f |= _CRTDBG_LEAK_CHECK_DF;     // should always use in debug build
	f |= _CRTDBG_CHECK_ALWAYS_DF;   // check on free AND alloc
	_CrtSetDbgFlag(f);

	//_CrtSetAllocHook( LocalMemAllocHook );
	//SetLocalMemWorkingSetLimit( 550 );
}

Debugger::Debugger() 
	: _pProcess(NULL)
	, _pProgram(NULL)
	, _pThread(NULL)
	, _quitRequested(false)
	, _verbose(false)
	, _loadCalled(false)
	, _loaded(false)
	, _started(false)
	, _paused(false)
	, _stopped(false)
	, _entryPointContinuePending(false)
{
	Log::Enable(false);
	_verbose = params.verbose;
	_engine = new MIEngine();
	//InitDebug();
	_cmdinput.setCallback(this);
	if (FAILED(_engine->Init(this))) {
		fprintf(stderr, "Cannot initialize debug engine\n");
		exit(-1);
	}
}

Debugger::~Debugger() {
}

void Debugger::writeOutput(std::wstring msg) {
	writeStdout(msg);
}

void Debugger::writeOutput(std::string msg) {
	writeStdout(toUtf16(msg));
}

void Debugger::writeOutput(const char * msg) {
	writeStdout(toUtf16(std::string(msg)));
}

void Debugger::writeOutput(const wchar_t * msg) {
	writeStdout(std::wstring(msg));
}

// MI interface stdout output: ch"msg_text"
void Debugger::writeStringMessage(wchar_t ch, std::wstring msg) {
	WstringBuffer buf;
	buf.append(ch);
	buf.appendStringLiteral(msg);
	writeStdout(buf.wstr());
}

// MI interface stdout output: ~"msg_text"
void Debugger::writeDebuggerMessage(std::wstring msg) {
	if (!params.miMode)
		writeStdout(msg);
	else
		writeStringMessage('~', msg);
}

// MI interface stdout output: [##requestId##]^result[,msg] -- same as writeResultMessage but msg is raw string
void Debugger::writeResultMessageRaw(ulong requestId, const wchar_t * status, std::wstring msg, wchar_t typeChar) {
	WstringBuffer buf;
	buf.appendUlongIfNonEmpty(requestId);
	buf.append(typeChar);
	buf.append(status);
	if (!msg.empty()) {
		buf.append(L",");
		buf.append(msg.c_str());
	}
	writeStdout(buf.wstr());
}

// MI interface stdout output: [##requestId##]^result[,"msg"]
void Debugger::writeResultMessage(ulong requestId, const wchar_t * status, std::wstring msg, wchar_t typeChar) {
	WstringBuffer buf;
	buf.appendUlongIfNonEmpty(requestId);
	buf.append(typeChar);
	buf.append(status);
	if (!msg.empty()) {
		buf.append(L",");
		buf.appendStringLiteral(msg);
	}
	writeStdout(buf.wstr());
}

// MI interface stdout output: [##requestId##]^error[,"msg"]
void Debugger::writeErrorMessage(ulong requestId, std::wstring msg, const wchar_t * errorCode) {
	if (params.miMode) {
		WstringBuffer buf;
		buf.appendUlongIfNonEmpty(requestId);
		buf.append('^');
		buf.append(L"error");
		buf.appendStringParam(L"msg", msg);
		if (errorCode && errorCode[0])
			buf.appendStringParam(L"code", std::wstring(errorCode));
		writeStdout(buf.wstr());
	}
	else
		writeStdout(msg);
}

void Debugger::showHelp() {
	wstring_vector res;
	getCommandsHelp(res, params.miMode);
	for (unsigned i = 0; i < res.size(); i++)
	    writeDebuggerMessage(res[i]);
}

/// called on new input line
void Debugger::onInputLine(std::wstring &s) {
	
	CRLog::trace("Input line: %s", toUtf8(s).c_str());
	if (s.empty())
		return;

	//if (_entryPointContinuePending) {
	//	_entryPointContinuePending = false;
	//	resume();
	//}

	MICommand cmd;
	if (!cmd.parse(s)) {
		writeErrorMessage(cmd.requestId, std::wstring(L"invalid command syntax: ") + s, L"undefined-command");
		return;
	}
	switch (cmd.commandId) {
	case CMD_UNKNOWN:
	default:
		if (cmd.miCommand)
			writeErrorMessage(cmd.requestId, std::wstring(L"Undefined MI command: ") + s, L"undefined-command");
		else
			writeErrorMessage(cmd.requestId, std::wstring(L"unknown command: ") + s, L"undefined-command");
		break;
	case CMD_GDB_EXIT:
		CRLog::info("quit requested");
		_quitRequested = true;
		if (params.miMode) {
			writeStdout(L"^exit");
			Sleep(10);
		}
		break;
	case CMD_HELP:
		showHelp();
		break;
	case CMD_EXEC_RUN:
		if (cmd.hasParam(std::wstring(L"--start")))
			params.stopOnEntry = true;
		run(cmd.requestId);
		break;
	case CMD_EXEC_CONTINUE:
		resume(cmd.requestId, cmd.threadId, true);
		break;
	case CMD_EXEC_INTERRUPT:
		causeBreak(cmd.requestId);
		break;
	case CMD_EXEC_FINISH:
		step(STEP_OUT, STEP_LINE, cmd.threadId, cmd.requestId);
		break;
	case CMD_EXEC_NEXT:
		step(STEP_OVER, STEP_LINE, cmd.threadId, cmd.requestId);
		break;
	case CMD_EXEC_NEXT_INSTRUCTION:
		step(STEP_OVER, STEP_INSTRUCTION, cmd.threadId, cmd.requestId);
		break;
	case CMD_EXEC_STEP:
		step(STEP_INTO, STEP_LINE, cmd.threadId, cmd.requestId);
		break;
	case CMD_EXEC_STEP_INSTRUCTION:
		step(STEP_INTO, STEP_INSTRUCTION, cmd.threadId, cmd.requestId);
		break;
	case CMD_BREAK_INSERT:
		handleBreakpointInsertCommand(cmd);
		break;
	case CMD_BREAK_DELETE:
		handleBreakpointDeleteCommand(cmd);
		break;
	case CMD_BREAK_ENABLE:
		handleBreakpointEnableCommand(cmd, true);
		break;
	case CMD_BREAK_DISABLE:
		handleBreakpointEnableCommand(cmd, false);
		break;
	case CMD_LIST_THREAD_GROUPS:
		{
			if (!_paused && (cmd.unnamedValue(0) == L"i1" || cmd.hasParam(L"--available"))) {
				writeErrorMessage(cmd.requestId, L"Can not fetch data now.\n");
				return;
			}
			if (cmd.unnamedValue(0) == L"i1") {
				handleThreadInfoCommand(cmd, false);
				return;
			}
			WstringBuffer buf;
			buf.appendUlongIfNonEmpty(cmd.requestId);
			buf.append(L"^done");
			buf.append(L",groups=[{");
			buf.appendStringParam(L"id", L"i1");
			buf.appendStringParam(L"type", L"process");
			buf.appendStringParam(L"pid", L"123"); // todo: add real PID
			buf.appendStringParamIfNonEmpty(L"executable", params.exename);
			buf.append(L"}]");
			writeStdout(buf.wstr());
		}
		break;
	case CMD_BREAK_LIST:
		handleBreakpointListCommand(cmd);
		break;
	case CMD_THREAD_INFO:
		handleThreadInfoCommand(cmd, false);
		break;
	case CMD_THREAD_LIST_IDS:
		handleThreadInfoCommand(cmd, true);
		break;
	case CMD_STACK_LIST_FRAMES:
		handleStackListFramesCommand(cmd, false);
		break;
	case CMD_STACK_INFO_DEPTH:
		handleStackListFramesCommand(cmd, true);
		break;
	//case CMD_STACK_LIST_ARGUMENTS:
	//	handleStackListVariablesCommand(cmd, false, true);
	//	break;
	case CMD_STACK_LIST_VARIABLES:
		handleStackListVariablesCommand(cmd, false, false);
		break;
	case CMD_STACK_LIST_LOCALS:
		handleStackListVariablesCommand(cmd, true, false);
		break;
	case CMD_VAR_CREATE:
	case CMD_VAR_UPDATE:
	case CMD_VAR_DELETE:
		handleVariableCommand(cmd);
		break;
	case CMD_VAR_SET_FORMAT:
		handleVarSetFormatCommand(cmd);
		break;
	case CMD_VAR_ASSIGN:
		handleVarAssignCommand(cmd);
		break;
	case CMD_VAR_LIST_CHILDREN:
		handleVarListChildrenCommand(cmd);
		break;
	case CMD_VAR_INFO_PATH_EXPRESSION:
	case CMD_VAR_EVALUATE_EXPRESSION:
	case CMD_VAR_SHOW_ATTRIBUTES:
	case CMD_VAR_INFO_TYPE:
	case CMD_VAR_INFO_EXPRESSION:
	case CMD_VAR_INFO_NUM_CHILDREN:
		handleVarInfoCommand(cmd);
		break;
	case CMD_LIST_FEATURES:
		{
			WstringBuffer buf;
			buf.appendUlongIfNonEmpty(cmd.requestId);
			// pseudo-console: -inferior-tty-set pseudo-console:COLSxROWS;INPUT-PIPE;OUTPUT-PIPE
			buf.append(L"^done,features=[\"frozen - varobjs\",\"pending - breakpoints\",\"thread-info\",\"pseudo-console\"]");
			//,\"breakpoint-notifications\",\"undefined-command-error-code\",\"exec-run-start-option\"
			writeStdout(buf.wstr());
		}
		break;
	case CMD_GDB_VERSION:
		writeStdout(L"~\"" VERSION_STRING L"\\n\"");
		writeStdout(L"~\"" VERSION_EXPLANATION_STRING L"\\n\"");
		writeResultMessage(cmd.requestId, L"done");
		break;
	case CMD_SET_INFERIOR_TTY:
		if (cmd.unnamedValues.size() != 1) {
			writeErrorMessage(cmd.requestId, L"tty device name is required");
			return;
		}
		{
			std::wstring device = unquoteString(cmd.unnamedValues[0]);
			params.setTty(device);
			writeResultMessage(cmd.requestId, L"done");
		}
		break;
	case CMD_ENVIRONMENT_CD:
		{
			if (cmd.unnamedValues.size() != 1) {
				writeErrorMessage(cmd.requestId, L"directory name parameter required");
				return;
			}
			std::wstring dir = unquoteString(cmd.unnamedValues[0]);
			params.setDir(dir);
			CRLog::info("Changing current directory to %s", toUtf8z(params.dir));
			if (SetCurrentDirectoryW(dir.c_str()) != TRUE)
				CRLog::error("Cannot change current directory to %s", toUtf8z(params.dir));
			writeResultMessage(cmd.requestId, L"done");
		}
		break;
	case CMD_GDB_SHOW:
		if (cmd.unnamedValue(0) == L"language") {
			writeResultMessageRaw(cmd.requestId, L"done", L"value=\"auto\"");
			return;
		}
		CRLog::warn("command -gdb-show is not implemented");
		writeResultMessage(cmd.requestId, L"done");
		break;
	case CMD_INTERPRETER_EXEC:
		if (cmd.unnamedValue(0) == L"console") {
			if (unquoteString(cmd.unnamedValue(1)) == L"show endian") {
				writeDebuggerMessage(L"The target endianness is set automatically (currently little endian)\n");
				writeResultMessage(cmd.requestId, L"done");
				return;
			}
			else if (unquoteString(cmd.unnamedValue(1)) == L"p/x (char)-1") {
				writeDebuggerMessage(L"$1 = 0xff\n");
				writeResultMessage(cmd.requestId, L"done");
				return;
			}
			else if (unquoteString(cmd.unnamedValue(1)) == L"kill") {
				stop(cmd.requestId);
				return;
			}
		}
		CRLog::warn("command -interpreter-exec is not implemented");
		writeResultMessage(cmd.requestId, L"done");
		break;
	case CMD_DATA_EVALUATE_EXPRESSION:
		handleDataEvaluateExpressionCommand(cmd);
		break;
	case CMD_DATA_DISASSEMBLE:
		handleDataDisassembleCommand(cmd);
		break;
	case CMD_DATA_READ_MEMORY_BYTES:
		handleDataReadMemoryBytesCommand(cmd);
		break;
	case CMD_DATA_WRITE_MEMORY_BYTES:
		handleDataWriteMemoryBytesCommand(cmd);
		break;
	case CMD_DATA_LIST_REGISTER_NAMES:
		handleDataListRegistersCommand(cmd, false);
		break;
	case CMD_DATA_LIST_REGISTER_VALUES:
		handleDataListRegistersCommand(cmd, true);
		break;
	case CMD_GDB_SET:
		CRLog::warn("command -gdb-set is not implemented");
		writeResultMessage(cmd.requestId, L"done");
		break;
	case CMD_MAINTENANCE:
		CRLog::warn("command maintenance is not implemented");
		writeStdout(L"&\"%s\\n\"", cmd.commandText.c_str());
		writeResultMessage(cmd.requestId, L"done");
		break;
	case CMD_ENABLE_PRETTY_PRINTING:
		CRLog::warn("command -enable-pretty-printing is not implemented");
		writeResultMessage(cmd.requestId, L"done");
		break;
	case CMD_HANDLE:
		// ignore, reply done
		writeResultMessage(cmd.requestId, L"done");
		break;
	case CMD_SOURCE:
		CRLog::warn("command source is not implemented");
		writeStdout(L"&\"source.gdbinit\\n\"");
		writeStdout(L"&\".gdbinit: No such file or directory.\\n\"");
		writeErrorMessage(cmd.requestId, L".gdbinit: No such file or directory.");
		break;
	case CMD_EXEC_ARGUMENTS:
		{
			if (_loadCalled) {
				// the program was created with its command line when it was loaded
				writeErrorMessage(cmd.requestId, L"-exec-arguments must precede -file-exec-and-symbols");
				break;
			}
			// like GDB: the text isn't parsed here; the program's runtime splits it as any command line
			std::wstring text = cmd.tail;
			// except for the option --thread-group ID of all MI commands (sent by Eclipse CDT)
			std::wstring name;
			std::wstring rest = text;
			if (parseIdentifier(rest, name) && name == L"--thread-group") {
				skipWhiteSpace(rest);
				size_t end = rest.find(L' ');
				text = end == std::wstring::npos ? std::wstring() : rest.substr(end + 1);
				skipWhiteSpace(text);
			}
			params.setArgsText(text);
			writeResultMessage(cmd.requestId, L"done");
		}
		break;
	case CMD_FILE_EXEC_AND_SYMBOLS:
		{
			if (cmd.unnamedValues.size() != 1) {
				writeErrorMessage(cmd.requestId, L"directory name parameter required");
				return;
			}
			std::wstring fn = unquoteString(cmd.unnamedValues[0]);
			params.setExecutable(fn);
			load(cmd.requestId, true);
			writeResultMessage(cmd.requestId, L"done");

		}
		break;
	}
}

static uint64_t nextVarId = 1;

// timeout for evaluating expressions and reading values, milliseconds
static const DWORD EVAL_TIMEOUT_MS = 5000;
// variable objects are evaluated again at each -var-update: no side effects, no function calls
static const EVALFLAGS VAR_EVAL_FLAGS = EVAL_NOSIDEEFFECTS | EVAL_NOFUNCEVAL;
// no filter for IDebugProperty2::EnumChildren (mago doesn't use it)
static const GUID noChildFilter = { 0 };
// fields read for variable objects
static const DEBUGPROP_INFO_FLAGS VAR_INFO_FIELDS = DEBUGPROP_INFO_NAME | DEBUGPROP_INFO_FULLNAME | DEBUGPROP_INFO_TYPE
	| DEBUGPROP_INFO_VALUE | DEBUGPROP_INFO_ATTRIB | DEBUGPROP_INFO_VALUE_AUTOEXPAND;

// frees the strings and the property of a DEBUG_PROPERTY_INFO
static void freePropertyInfo(DEBUG_PROPERTY_INFO & info) {
	if (info.bstrName) SysFreeString(info.bstrName);
	if (info.bstrFullName) SysFreeString(info.bstrFullName);
	if (info.bstrType) SysFreeString(info.bstrType);
	if (info.bstrValue) SysFreeString(info.bstrValue);
	if (info.pProperty) info.pProperty->Release();
	memset(&info, 0, sizeof(info));
}

// the frame of variable objects created for the current frame: its thread, its depth from the bottom of the stack
// and its function, which stay the same while the program steps in it (the code address changes, and mago doesn't
// report stack ranges of frames); a recursive call is another frame
static std::wstring getFrameId(IDebugThread2 * thread, IDebugStackFrame2 * frame, ULONG depth) {
	DWORD threadId = 0;
	thread->GetThreadId(&threadId);
	std::wstring res = toWstring((uint64_t)threadId) + L":" + toWstring((uint64_t)depth) + L":";
	IDebugCodeContext2 * code = NULL;
	if (SUCCEEDED(frame->GetCodeContext(&code)) && code) {
		CONTEXT_INFO info;
		memset(&info, 0, sizeof(info));
		if (SUCCEEDED(code->GetInfo(CIF_FUNCTION, &info)))
			res += fromBSTR(info.bstrFunction);
		code->Release();
	}
	return res;
}

// evaluates an expression in a stack frame with mago's expression evaluator; returns the value (the caller releases
// it), or NULL with the error message in `error`
static IDebugProperty2 * evaluateInFrame(IDebugStackFrame2 * frame, const std::wstring & expr, EVALFLAGS flags, std::wstring & error) {
	IDebugExpressionContext2 * context = NULL;
	if (FAILED(frame->GetExpressionContext(&context)) || !context) {
		error = L"No expression context";
		return NULL;
	}
	IDebugExpression2 * parsed = NULL;
	BSTR parseError = NULL;
	UINT errorPos = 0;
	HRESULT hr = context->ParseText(expr.c_str(), PARSE_EXPRESSION, 10, &parsed, &parseError, &errorPos);
	context->Release();
	std::wstring parseErrorText = fromBSTR(parseError);
	if (FAILED(hr) || !parsed) {
		error = parseErrorText.empty() ? std::wstring(L"Cannot parse ") + expr : parseErrorText;
		return NULL;
	}
	IDebugProperty2 * prop = NULL;
	hr = parsed->EvaluateSync(flags, EVAL_TIMEOUT_MS, NULL, &prop);
	parsed->Release();
	if (FAILED(hr) || !prop) {
		error = std::wstring(L"Cannot evaluate ") + expr;
		return NULL;
	}
	return prop;
}

// the number of children of a value
static int countChildren(IDebugProperty2 * prop) {
	IEnumDebugPropertyInfo2 * children = NULL;
	ULONG count = 0;
	if (SUCCEEDED(prop->EnumChildren(DEBUGPROP_INFO_NAME, 10, noChildFilter, DBG_ATTRIB_ALL, NULL, EVAL_TIMEOUT_MS, &children)) && children) {
		children->GetCount(&count);
		children->Release();
	}
	return (int)count;
}

// sets the type, value, path expression and number of children of a variable object from the info of its value
// (the info's strings are taken); returns false if the value is an error (its message is the variable's value)
static bool setVariableInfo(VariableObject * var, DEBUG_PROPERTY_INFO & info, IDebugProperty2 * prop) {
	var->type = fromBSTR(info.bstrType);
	var->value = fromBSTR(info.bstrValue);
	std::wstring fullName = fromBSTR(info.bstrFullName);
	if (!fullName.empty())
		var->pathExpr = fullName;
	var->editable = (info.dwAttrib & (DBG_ATTRIB_VALUE_READONLY | DBG_ATTRIB_VALUE_ERROR)) == 0;
	if (info.dwAttrib & DBG_ATTRIB_VALUE_ERROR) {
		var->numChild = 0;
		return false;
	}
	var->numChild = (info.dwAttrib & DBG_ATTRIB_OBJ_IS_EXPANDABLE) && prop ? countChildren(prop) : 0;
	return true;
}

// whether a value has children now, from its attributes (a variable object's numChild changes only with -var-update,
// not with -var-assign); true if they can't be read: then the children are listed as the evaluator enumerates them
static bool hasChildren(IDebugProperty2 * prop) {
	DEBUG_PROPERTY_INFO info;
	memset(&info, 0, sizeof(info));
	if (FAILED(prop->GetPropertyInfo(DEBUGPROP_INFO_ATTRIB, 10, EVAL_TIMEOUT_MS, NULL, 0, &info)))
		return true;
	bool res = (info.dwAttrib & DBG_ATTRIB_OBJ_IS_EXPANDABLE) && !(info.dwAttrib & DBG_ATTRIB_VALUE_ERROR);
	freePropertyInfo(info);
	return res;
}

// reads the type, value, path expression and number of children of an evaluated value into a variable object;
// returns false (with the message in `error`) if the value is an evaluation error
static bool readVariableInfo(IDebugProperty2 * prop, VariableObject * var, std::wstring & error) {
	DEBUG_PROPERTY_INFO info;
	memset(&info, 0, sizeof(info));
	if (FAILED(prop->GetPropertyInfo(VAR_INFO_FIELDS, var->radix, EVAL_TIMEOUT_MS, NULL, 0, &info))) {
		error = L"Cannot read value";
		return false;
	}
	bool ok = setVariableInfo(var, info, prop);
	if (!ok)
		error = var->value;
	freePropertyInfo(info);
	return ok;
}

// the exp of a child (its name among the children): GDB's form "3" for the array element "[3]"
static std::wstring childExp(const std::wstring & name) {
	if (name.length() > 2 && name[0] == '[' && name[name.length() - 1] == ']') {
		std::wstring index = name.substr(1, name.length() - 2);
		uint64_t n = 0;
		if (toUlong(index, n))
			return index;
	}
	return name;
}

// a part of a variable object name made from a child's exp: no spaces or dots (the separator of child names)
static std::wstring childNamePart(const std::wstring & exp) {
	std::wstring res = exp;
	for (size_t i = 0; i < res.length(); i++)
		if (res[i] == '.' || res[i] == ' ' || res[i] == '\t' || res[i] == '"')
			res[i] = '_';
	return res;
}

// called to handle -data-evaluate-expression command
void Debugger::handleDataEvaluateExpressionCommand(MICommand & cmd) {
	WstringBuffer buf;
	buf.appendUlongIfNonEmpty(cmd.requestId);
	if (cmd.unnamedValue(0) == L"sizeof (void*)" || cmd.unnamedValue(0) == L"\"sizeof (void*)\"") {
		writeResultMessageRaw(cmd.requestId, L"done", L"value=\"4\"");
		return;
	}
	std::wstring expr = unquoteMIString(cmd.unnamedValue(0));
	DWORD threadId = cmd.threadId;
	DWORD frameIndex = cmd.frameId;
	// returns stack frame if found
	IDebugStackFrame2 * frame = getStackFrame(threadId, frameIndex);
	if (!frame) {
		writeErrorMessage(cmd.requestId, L"cannot find specified thread or stack frame");
		return;
	}
	std::wstring error;
	// evaluated once, as in GDB: assignments are allowed
	IDebugProperty2 * prop = evaluateInFrame(frame, expr, 0, error);
	frame->Release();
	if (prop) {
		VariableObjectRef var = new VariableObject();
		bool ok = readVariableInfo(prop, var.Get(), error);
		prop->Release();
		if (ok) {
			buf.append(L"^done");
			buf.appendStringParam(L"value", var->value);
			writeStdout(buf.wstr());
			return;
		}
	}
	writeErrorMessage(cmd.requestId, error.empty() ? std::wstring(L"Cannot evaluate ") + quoteString(expr) : error);
}

// called to handle variable commands
void Debugger::handleVariableCommand(MICommand & cmd) {
	WstringBuffer buf;
	buf.appendUlongIfNonEmpty(cmd.requestId);
	std::wstring name = cmd.unnamedValue(0);

	if (cmd.commandName == L"-var-delete") {
		// -c deletes only the children
		if (name == L"-c") {
			name = cmd.unnamedValue(1);
			if (_varList.find(name).Get()) {
				_varList.removeChildren(name);
				buf.append(L"^done");
				writeStdout(buf.wstr());
				return;
			}
		}
		// deleting a variable object deletes its children too
		else if (_varList.remove(name)) {
			buf.append(L"^done");
			writeStdout(buf.wstr());
			return;
		}
		writeErrorMessage(cmd.requestId, std::wstring(L"No variable ") + quoteString(name));
		return;
	}
	bool isVarCreate = cmd.commandName == L"-var-create";
	bool isVarUpdate = cmd.commandName == L"-var-update";
	if (!isVarCreate && !isVarUpdate) {
		writeErrorMessage(cmd.requestId, std::wstring(L"Not supported: ") + cmd.commandName);
		return;
	}
	if (!_paused || _stopped) {
		writeErrorMessage(cmd.requestId, L"Cannot evaluate variables of a running or terminated process");
		return;
	}

	// returns stack frame if found
	IDebugThread2 * thread = findThreadById(cmd.threadId);
	ULONG frameCount = 0;
	IDebugStackFrame2 * frame = thread ? getStackFrame(thread, cmd.frameId, &frameCount) : NULL;
	if (!frame) {
		writeErrorMessage(cmd.requestId, L"cannot find specified thread or stack frame");
		return;
	}
	std::wstring frameId = getFrameId(thread, frame, frameCount - cmd.frameId);

	if (isVarCreate) {
		std::wstring addr = cmd.unnamedValue(1);
		std::wstring expr = unquoteMIString(cmd.unnamedValue(2));
		// "-": a name is given when the variable object is created
		bool autoName = name == L"-";
		if (autoName) {
			while (_varList.find(std::wstring(L"var") + toWstring(nextVarId)).Get())
				nextVarId++; // a name given by the client
			name = std::wstring(L"var") + toWstring(nextVarId);
		}
		if (addr == L"*")
			addr = frameId; // "@": a floating variable object, evaluated in the current frame
		if (name.empty() || addr.empty() || expr.empty()) {
			frame->Release();
			writeErrorMessage(cmd.requestId, L"Invalid -var-create command");
			return;
		}
		std::wstring error;
		// evaluated again at each -var-update
		IDebugProperty2 * prop = evaluateInFrame(frame, expr, VAR_EVAL_FLAGS, error);
		frame->Release();
		VariableObjectRef var = new VariableObject();
		var->name = name;
		var->frame = addr;
		var->expr = expr;
		var->exp = expr;
		var->pathExpr = expr;
		if (!prop || !readVariableInfo(prop, var.Get(), error)) {
			if (prop)
				prop->Release();
			writeErrorMessage(cmd.requestId, error);
			return;
		}
		var->setProperty(prop);
		if (autoName)
			nextVarId++;
		_varList.remove(name); // a variable object with the same name is replaced
		_varList.push_back(var);
		buf.append(L"^done");
		var->dumpVariableInfo(buf, false);
		buf.appendStringParam(L"has_more", L"0");
		writeStdout(buf.wstr());
		return;
	}

	// -var-update: the values are evaluated again (by their path expressions), changed ones are listed
	bool allVars = name == L"*";
	std::wstring childPrefix = name + L".";
	VariableObjectRef single;
	if (!allVars) {
		single = _varList.find(name);
		if (!single.Get()) {
			frame->Release();
			writeErrorMessage(cmd.requestId, std::wstring(L"No variable ") + quoteString(name));
			return;
		}
	}
	buf.append(L"^done,changelist=[");
	bool first = true;
	for (size_t i = 0; i < _varList.size(); i++) {
		VariableObjectRef var = _varList[i];
		// a variable object and its children
		if (!allVars && var.Get() != single.Get() && var->name.compare(0, childPrefix.length(), childPrefix) != 0)
			continue;
		std::wstring oldValue = var->value;
		bool wasInScope = var->inScope;
		int oldNumChild = var->numChild;
		std::wstring error;
		IDebugProperty2 * prop = var->frame == frameId || var->frame == L"@"
			? evaluateInFrame(frame, var->pathExpr, VAR_EVAL_FLAGS, error) : NULL;
		// read into another object: an error result mustn't replace the type and the path
		VariableObjectRef updated = new VariableObject();
		updated->pathExpr = var->pathExpr;
		updated->radix = var->radix;
		if (prop && readVariableInfo(prop, updated.Get(), error)) {
			var->type = updated->type;
			var->value = updated->value;
			var->pathExpr = updated->pathExpr;
			var->numChild = updated->numChild;
			var->editable = updated->editable;
			var->setProperty(prop);
			var->inScope = true;
		} else {
			if (prop)
				prop->Release();
			var->setProperty(NULL); // its children can't be listed from the old value
			var->inScope = false;
		}
		if (var->value == oldValue && var->inScope == wasInScope && var->numChild == oldNumChild)
			continue;
		if (var->numChild != oldNumChild)
			_varList.removeChildren(var->name); // listed again when needed
		if (!first)
			buf.append(L",");
		first = false;
		buf.append(L"{");
		var->dumpVariableInfo(buf, true, cmd.printLevel != PRINT_NO_VALUES);
		if (var->numChild != oldNumChild)
			buf.appendStringParam(L"new_num_children", toWstring(var->numChild));
		buf.appendStringParam(L"has_more", L"0");
		buf.append(L"}");
	}
	buf.append(L"]");
	frame->Release();
	writeStdout(buf.wstr());
}

// called to handle -var-list-children command
void Debugger::handleVarListChildrenCommand(MICommand & cmd) {
	WstringBuffer buf;
	buf.appendUlongIfNonEmpty(cmd.requestId);
	std::wstring name = cmd.unnamedValue(0);
	VariableObjectRef var = _varList.find(name);
	if (!var.Get()) {
		writeErrorMessage(cmd.requestId, std::wstring(L"No variable ") + quoteString(name));
		return;
	}
	if (!_paused || _stopped) {
		writeErrorMessage(cmd.requestId, L"Cannot list children of variables of a running or terminated process");
		return;
	}
	uint64_t from = 0;
	uint64_t to = UINT64_MAX;
	if (cmd.unnamedValues.size() >= 3) {
		std::wstring fromText = cmd.unnamedValue(1);
		std::wstring toText = cmd.unnamedValue(2);
		// a negative bound means all children, as in GDB
		bool all = (!fromText.empty() && fromText[0] == '-') || (!toText.empty() && toText[0] == '-');
		if (!all && (!toUlong(fromText, from) || !toUlong(toText, to))) {
			writeErrorMessage(cmd.requestId, L"Invalid -var-list-children range");
			return;
		}
		if (all) {
			from = 0;
			to = UINT64_MAX;
		}
	}
	ULONG count = 0;
	IEnumDebugPropertyInfo2 * children = NULL;
	// none for a value that has no children: the evaluator lists one for a null pointer, an error
	if (var->getProperty() && hasChildren(var->getProperty()) && SUCCEEDED(var->getProperty()->EnumChildren(VAR_INFO_FIELDS | DEBUGPROP_INFO_PROP, var->radix,
			noChildFilter, DBG_ATTRIB_ALL, NULL, EVAL_TIMEOUT_MS, &children)) && children)
		children->GetCount(&count);
	// children listed again replace the old ones
	_varList.removeChildren(name);
	WstringBuffer list;
	uint64_t index = from < count ? from : count;
	bool failed = children && index > 0 && FAILED(children->Skip((ULONG)index));
	uint64_t listed = 0;
	for (; children && !failed && index < count && index < to; index++) {
		DEBUG_PROPERTY_INFO info;
		memset(&info, 0, sizeof(info));
		ULONG fetched = 0;
		if (FAILED(children->Next(1, &info, &fetched)) || fetched != 1) {
			failed = true;
			break;
		}
		VariableObjectRef child = new VariableObject();
		std::wstring childName = fromBSTR(info.bstrName);
		// the pointee of a pointer has no name in the evaluator, and its full name is "*(<parent>)": "*ip" for the
		// pointer "ip", as in GDB (other children without a name, members that failed early, have no full name)
		bool pointee = childName.empty() && info.bstrFullName && wcsncmp(info.bstrFullName, L"*(", 2) == 0;
		child->exp = pointee ? L"*" + var->exp : childExp(childName);
		child->name = name + L"." + childNamePart(child->exp);
		child->frame = var->frame;
		child->expr = child->exp;
		child->radix = var->radix; // the parent's format
		child->format = var->format;
		IDebugProperty2 * prop = info.pProperty;
		info.pProperty = NULL; // taken by the child
		// a value that can't be read (an error message) counts as out of scope, as after -var-update
		child->inScope = setVariableInfo(child.Get(), info, prop);
		child->setProperty(prop);
		freePropertyInfo(info);
		// a child without a full name from the evaluator: its path is made from the parent's
		if (child->pathExpr.empty())
			child->pathExpr = pointee
				? L"*(" + var->pathExpr + L")"
				: child->exp != childName
				? L"(" + var->pathExpr + L")[" + child->exp + L"]"
				: L"(" + var->pathExpr + L")." + child->exp;
		_varList.remove(child->name);
		_varList.push_back(child);
		if (listed++)
			list.append(L",");
		list.append(L"child={");
		list.appendStringParam(L"name", child->name);
		list.appendStringParam(L"exp", child->exp);
		list.appendStringParam(L"numchild", toWstring(child->numChild));
		if (cmd.printLevel == PRINT_ALL_VALUES || (cmd.printLevel == PRINT_SIMPLE_VALUES && child->numChild == 0))
			list.appendStringParam(L"value", child->value);
		list.appendStringParam(L"type", child->type);
		list.append(L"}");
	}
	if (children)
		children->Release();
	// numchild: the number of children listed, as in GDB; has_more: the range ended before the last child
	buf.append(L"^done");
	buf.appendStringParam(L"numchild", toWstring(listed));
	buf.append(L",children=[");
	buf.append(list.c_str(), list.length());
	buf.append(L"]");
	buf.appendStringParam(L"has_more", !failed && index < count ? L"1" : L"0");
	writeStdout(buf.wstr());
}

// called to handle -var-info-path-expression and -var-evaluate-expression commands
void Debugger::handleVarInfoCommand(MICommand & cmd) {
	WstringBuffer buf;
	buf.appendUlongIfNonEmpty(cmd.requestId);
	std::wstring name = cmd.unnamedValue(0);
	VariableObjectRef var = _varList.find(name);
	if (!var.Get()) {
		writeErrorMessage(cmd.requestId, std::wstring(L"No variable ") + quoteString(name));
		return;
	}
	buf.append(L"^done");
	if (cmd.commandName == L"-var-info-path-expression")
		buf.appendStringParam(L"path_expr", var->pathExpr);
	else if (cmd.commandName == L"-var-show-attributes")
		buf.appendStringParam(L"attr", var->editable ? L"editable" : L"noneditable");
	else if (cmd.commandName == L"-var-info-type")
		buf.appendStringParam(L"type", var->type);
	else if (cmd.commandName == L"-var-info-expression") {
		buf.appendStringParam(L"lang", L"D");
		buf.appendStringParam(L"exp", var->exp);
	} else if (cmd.commandName == L"-var-info-num-children")
		buf.appendStringParam(L"numchild", toWstring(var->numChild));
	else
		buf.appendStringParam(L"value", var->value);
	writeStdout(buf.wstr());
}

// the stack frame of a variable object: the one its frame id names (thread, depth from the bottom of the stack and
// function), the command's frame for a floating one; the caller releases it; NULL if the frame isn't on the stack
IDebugStackFrame2 * Debugger::getVariableFrame(VariableObject * var, MICommand & cmd) {
	if (var->frame == L"@")
		return getStackFrame(cmd.threadId, cmd.frameId);
	size_t colon1 = var->frame.find(L':');
	size_t colon2 = colon1 == std::wstring::npos ? std::wstring::npos : var->frame.find(L':', colon1 + 1);
	uint64_t threadId = 0;
	uint64_t depth = 0;
	if (colon2 == std::wstring::npos || !toUlong(var->frame.substr(0, colon1), threadId)
			|| !toUlong(var->frame.substr(colon1 + 1, colon2 - colon1 - 1), depth) || !threadId)
		return NULL;
	IDebugThread2 * thread = findThreadById((DWORD)threadId);
	if (!thread)
		return NULL;
	ULONG count = 0;
	IDebugStackFrame2 * top = getStackFrame(thread, 0, &count);
	if (top)
		top->Release();
	if (depth == 0 || depth > count)
		return NULL;
	IDebugStackFrame2 * frame = getStackFrame(thread, (unsigned)(count - depth));
	if (frame && getFrameId(thread, frame, (ULONG)depth) != var->frame) {
		frame->Release(); // another function at that depth now
		return NULL;
	}
	return frame;
}

// called to handle -var-assign command: assigns the value of an expression to a variable object
void Debugger::handleVarAssignCommand(MICommand & cmd) {
	WstringBuffer buf;
	buf.appendUlongIfNonEmpty(cmd.requestId);
	std::wstring name = cmd.unnamedValue(0);
	std::wstring expr = unquoteMIString(cmd.unnamedValue(1));
	VariableObjectRef var = _varList.find(name);
	if (!var.Get()) {
		writeErrorMessage(cmd.requestId, std::wstring(L"No variable ") + quoteString(name));
		return;
	}
	if (expr.empty()) {
		writeErrorMessage(cmd.requestId, L"-var-assign: Usage: NAME EXPRESSION");
		return;
	}
	if (!var->editable || !var->inScope) {
		writeErrorMessage(cmd.requestId, L"-var-assign: Variable object is not editable");
		return;
	}
	if (!_paused || _stopped) {
		writeErrorMessage(cmd.requestId, L"Cannot assign variables of a running or terminated process");
		return;
	}
	IDebugStackFrame2 * frame = getVariableFrame(var.Get(), cmd);
	if (!frame) {
		writeErrorMessage(cmd.requestId, L"-var-assign: the frame of the variable object is not on the stack");
		return;
	}
	// assigned as the evaluator's own SetValueAsString does, with side effects allowed
	std::wstring error;
	IDebugProperty2 * assigned = evaluateInFrame(frame, L"(" + var->pathExpr + L") = (" + expr + L")", 0, error);
	VariableObjectRef result = new VariableObject();
	result->radix = var->radix;
	bool ok = assigned && readVariableInfo(assigned, result.Get(), error);
	if (assigned)
		assigned->Release();
	if (!ok) {
		frame->Release();
		writeErrorMessage(cmd.requestId, error.empty() ? std::wstring(L"Cannot assign ") + quoteString(expr) : error);
		return;
	}
	// the new value of the variable object (else the value of the assignment); its number of children is left
	// for -var-update to report
	std::wstring newValue = result->value;
	VariableObjectRef reread = new VariableObject();
	reread->radix = var->radix;
	reread->pathExpr = var->pathExpr;
	IDebugProperty2 * prop = evaluateInFrame(frame, var->pathExpr, VAR_EVAL_FLAGS, error);
	frame->Release();
	if (prop && readVariableInfo(prop, reread.Get(), error)) {
		newValue = reread->value;
		var->setProperty(prop);
	} else if (prop) {
		prop->Release();
	}
	var->value = newValue;
	buf.append(L"^done");
	buf.appendStringParam(L"value", var->value);
	writeStdout(buf.wstr());
}

// called to handle -var-set-format command: natural and decimal, or hexadecimal values
void Debugger::handleVarSetFormatCommand(MICommand & cmd) {
	WstringBuffer buf;
	buf.appendUlongIfNonEmpty(cmd.requestId);
	std::wstring name = cmd.unnamedValue(0);
	std::wstring format = cmd.unnamedValue(1);
	VariableObjectRef var = _varList.find(name);
	if (!var.Get()) {
		writeErrorMessage(cmd.requestId, std::wstring(L"No variable ") + quoteString(name));
		return;
	}
	int radix;
	if (format == L"natural" || format == L"decimal")
		radix = 10;
	else if (format == L"hexadecimal")
		radix = 16;
	else {
		writeErrorMessage(cmd.requestId, std::wstring(L"Unsupported format: ") + format);
		return;
	}
	var->radix = radix;
	var->format = format;
	// the value of the last evaluation in the new format (the memory is read: only while paused)
	std::wstring error;
	VariableObjectRef result = new VariableObject();
	result->radix = radix;
	if (_paused && !_stopped && var->getProperty() && readVariableInfo(var->getProperty(), result.Get(), error))
		var->value = result->value;
	buf.append(L"^done");
	buf.appendStringParam(L"format", format);
	buf.appendStringParam(L"value", var->value);
	writeStdout(buf.wstr());
}

// called to handle -stack-list-variables command
void Debugger::handleStackListVariablesCommand(MICommand & cmd, bool localsOnly, bool argsOnly) {
	UNREFERENCED_PARAMETER(argsOnly);
	if (!_paused || _stopped) {
		writeErrorMessage(cmd.requestId, L"Cannot get variables for running or terminated process");
		return;
	}

	WstringBuffer buf;
	buf.appendUlongIfNonEmpty(cmd.requestId);
	// start list
	if (localsOnly)
		buf.append(L"^done,locals=[");
	else
		buf.append(L"^done,variables=[");

	DWORD threadId = cmd.threadId;
	DWORD frameIndex = cmd.frameId;

	int level = cmd.printLevel;

	// returns stack frame if found
	IDebugStackFrame2 * frame = getStackFrame(threadId, frameIndex);
	if (!frame) {
		writeErrorMessage(cmd.requestId, L"cannot find specified thread or stack frame");
		return;
	}
	bool includeArgs = !localsOnly;
	bool fullSyntax = !localsOnly;
	LocalVariableList list;
	if (frame && getLocalVariables(frame, list, includeArgs)) {
		for (unsigned i = 0; i < list.size(); i++) {
			if (i != 0)
				buf.append(L",");
			list[i]->dumpMiVariable(buf, level != PRINT_NO_VALUES ? true : false, level != PRINT_NO_VALUES ? true : false, fullSyntax);
		}
	}
	
	//// fake output for testing
	//buf.append(L"{name=\"x\",value=\"11\"},{name=\"s\",value=\"{a = 1, b = 2}\"}");

	// end of list
	buf.append(L"]");
	writeStdout(buf.wstr());
}

#define MAX_FRAMES 100
// called to handle -stack-list-frames command and -stack-info-depth
void Debugger::handleStackListFramesCommand(MICommand & cmd, bool depthOnly) {
	if (!_paused || _stopped) {
		writeErrorMessage(cmd.requestId, L"Cannot get frames info for running or terminated process");
		return;
	}
	int maxDepth = 0;
	int depth = 0;
	if (depthOnly) {
		uint64_t n = 0;
		if (toUlong(cmd.unnamedValue(0), n))
			maxDepth = (int)n;
	}
	DWORD tid = cmd.threadId;
	IDebugThread2 * pThread = findThreadById(tid);
	StackFrameInfo frameInfos[MAX_FRAMES];
	unsigned minIndex = 0;
	unsigned maxIndex = MAX_FRAMES - 1;
	if (cmd.unnamedValues.size() >= 2) {
		uint64_t n1 = 0;
		uint64_t n2 = 0;
		if (toUlong(cmd.unnamedValues[0], n1) && toUlong(cmd.unnamedValues[0], n2)) {
			minIndex = (int)n1;
			maxIndex = (int)n2;
			if (maxIndex >= minIndex + MAX_FRAMES)
				maxIndex = minIndex + MAX_FRAMES - 1;
		}
	}
	unsigned frameCount = getThreadFrameContext(pThread, frameInfos, minIndex, maxIndex);
	if (!frameCount) {
		writeErrorMessage(cmd.requestId, L"Cannot get frames info");
		return;
	}
	WstringBuffer buf;
	buf.appendUlongIfNonEmpty(cmd.requestId);
	buf.append(L"^done");
	if (depthOnly) {
		depth = frameCount;
		if (maxDepth && depth > maxDepth)
			depth = maxDepth;
		buf.appendUlongParamAsString(L"depth", depth);
	}
	else {
		buf.append(L",stack=[");
		for (unsigned i = 0; i < frameCount; i++) {
			if (i > 0)
				buf.append(L",");
			buf.append(L"frame=");
			frameInfos[i].dumpMIFrame(buf, true);
		}
		buf.append(L"]");
	}
	writeStdout(buf.wstr());
}

// called to handle -thread-info command
void Debugger::handleThreadInfoCommand(MICommand & cmd, bool idsOnly) {
	if (!_paused || _stopped || !_pThread || !_pProgram) {
		writeErrorMessage(cmd.requestId, std::wstring(L"Execution is not paused"));
		return;
	}
	uint64_t threadId = 0;
	if (!idsOnly)
		toUlong(cmd.tail, threadId);
	WstringBuffer buf;
	buf.appendUlongIfNonEmpty(cmd.requestId);
	buf.append(!idsOnly ? L"^done,threads=[" : L"^done,thread-ids={");


	IEnumDebugThreads2* pThreadList = NULL;
	ULONG count = 0;
	if (SUCCEEDED(_pProgram->EnumThreads(&pThreadList)) && pThreadList && SUCCEEDED(pThreadList->GetCount(&count))) {
		bool firstThread = true;
		for (ULONG i = 0; i < count; i++) {
			IDebugThread2 * thread = NULL;
			ULONG fetched = 0;
			if (FAILED(pThreadList->Next(1, &thread, &fetched)) || fetched != 1 || !thread) {
				break;
			}
			DWORD id = 0;
			if (SUCCEEDED(thread->GetThreadId(&id))) {
				if (idsOnly) {
					//if (!firstThread)
					//	buf.append(L",");
					buf.appendUlongParamAsString(L"thread-id", id);
					//firstThread = false;
				} else if (id == threadId || threadId == 0) {
					StackFrameInfo frameInfo;
					if (getThreadFrameContext(thread, &frameInfo)) {
						// append thread information
						if (!firstThread)
							buf.append(L",");
						buf.append(L"{");
						buf.appendUlongParamAsString(L"id", id);
						buf.appendUlongParamAsString(L"target-id", id);
						buf.append(L",frame=");
						frameInfo.dumpMIFrame(buf);
						buf.append(L",state=\"stopped\"");
						buf.append(L"}");
						thread->Release();
						firstThread = false;
					}
				}
			}
			thread->Release();
		}
		pThreadList->Release();
	}

	buf.append(idsOnly ? L"}" : L"]");
	DWORD currentThreadId = 0;
	_pThread->GetThreadId(&currentThreadId);
	buf.appendUlongParamAsString(L"current-thread-id", currentThreadId);
	if (idsOnly)
		buf.appendUlongParamAsString(L"number-of-threads", count);
	writeStdout(buf.wstr());
}

// called to handle breakpoint list command
void Debugger::handleBreakpointListCommand(MICommand & cmd) {
	TimeCheckedGuardedArea guard(_bpGuard, "breakpoints");
	WstringBuffer buf;
	buf.appendUlongIfNonEmpty(cmd.requestId);
	buf.append(L"^done,");
	buf.append(L"BreakpointTable={");
	buf.appendUlongParamAsString(L"nr_rows", _breakpointList.size());
	buf.appendUlongParamAsString(L"nr_cols", 6);
	buf.append(L",");
	buf.append(L"hdr = [{width = \"3\", alignment = \"-1\", col_name = \"number\", colhdr = \"Num\"},");
	buf.append(L"{ width = \"14\",alignment = \"-1\",col_name = \"type\",colhdr = \"Type\" },");
	buf.append(L"{ width = \"4\",alignment = \"-1\",col_name = \"disp\",colhdr = \"Disp\" },");
	buf.append(L"{ width = \"3\",alignment = \"-1\",col_name = \"enabled\",colhdr = \"Enb\" },");
	buf.append(L"{ width = \"10\",alignment = \"-1\",col_name = \"addr\",colhdr = \"Address\" },");
	buf.append(L"{ width = \"40\",alignment = \"2\",col_name = \"what\",colhdr = \"What\" }],");
	buf.append(L",body=[");
	for (unsigned i = 0; i < _breakpointList.size(); i++) {
		if (i > 0)
			buf.append(L",");
		_breakpointList[i]->printBreakpointInfo(buf);
	}
	buf.append(L"]}");
	writeStdout(buf.wstr());
}

BreakpointInfoRef Debugger::findBreakpointById(uint64_t id) {
	TimeCheckedGuardedArea guard(_bpGuard, "breakpoints");
	return _breakpointList.findById(id);
}

// called to handle breakpoint enable/disable commands
void Debugger::handleBreakpointEnableCommand(MICommand & cmd, bool enable) {
	// check all ids
	bool foundValidIds = false;
	bool foundErrors = false;
	for (unsigned i = 0; i < cmd.unnamedValues.size(); i++) {
		uint64_t id;
		BreakpointInfoRef bp;
		if (toUlong(cmd.unnamedValues[i], id)) {
			bp = findBreakpointById(id);
			if (bp.Get()) {
				// OK
				foundValidIds = true;
			}
			else {
				writeErrorMessage(cmd.requestId, std::wstring(L"Breakpoint not found: ") + cmd.unnamedValues[i]);
				foundErrors = true;
			}
		}
		else {
			writeErrorMessage(cmd.requestId, std::wstring(L"Invalid breakpoint number: ") + cmd.unnamedValues[i]);
			foundErrors = true;
		}
	}
	if (foundErrors)
		return;
	if (!foundValidIds) {
		writeErrorMessage(cmd.requestId, std::wstring(enable ? L"No breakpoints to enable" : L"No breakpoints to disable"));
		return;
	}

	for (unsigned i = 0; i < cmd.unnamedValues.size(); i++) {
		uint64_t id;
		BreakpointInfoRef bp;
		if (toUlong(cmd.unnamedValues[i], id)) {
			bp = findBreakpointById(id);
			if (bp.Get()) {
				// the pending breakpoint's state applies to later bindings (a pending -f
				// breakpoint), the bound breakpoints' to the current ones. The engine is called
				// without _bpGuard. The state is recorded first: a bound event that adds bound
				// breakpoints after the copy below sets them to it (OnDebugBreakpointBound).
				IDebugPendingBreakpoint2 * pPendingBP = NULL;
				{
					TimeCheckedGuardedArea guard(_bpGuard, "breakpoints");
					bp->enabled = enable;
					pPendingBP = bp->getPendingBreakpoint();
				}
				if (pPendingBP && FAILED(pPendingBP->Enable(enable ? TRUE : FALSE))) {
					CRLog::error("Failed to enable/disable breakpoint");
				}
				std::vector<IDebugBoundBreakpoint2 *> boundBPs;
				{
					TimeCheckedGuardedArea guard(_bpGuard, "breakpoints");
					boundBPs = bp->getBoundBreakpoints();
					for (size_t j = 0; j < boundBPs.size(); j++)
						boundBPs[j]->AddRef();
				}
				for (size_t j = 0; j < boundBPs.size(); j++) {
					HRESULT hr = boundBPs[j]->Enable(enable ? TRUE : FALSE);
					// E_BP_DELETED: its module was unloaded meanwhile
					if (FAILED(hr) && hr != E_BP_DELETED) {
						CRLog::error("Failed to enable/disable breakpoint");
					}
					boundBPs[j]->Release();
				}
				TimeCheckedGuardedArea guard(_bpGuard, "breakpoints");
				WstringBuffer buf;
				buf.append(L"=breakpoint-modified,bkpt=");
				bp->printBreakpointInfo(buf);
				writeStdout(buf.wstr());
			}
		}
	}

	writeResultMessage(cmd.requestId, L"done");
}

// called to handle breakpoint delete command
void Debugger::handleBreakpointDeleteCommand(MICommand & cmd) {
	// check all ids
	bool foundValidIds = false;
	bool foundErrors = false;
	for (unsigned i = 0; i < cmd.unnamedValues.size(); i++) {
		uint64_t id;
		BreakpointInfoRef bp;
		if (toUlong(cmd.unnamedValues[i], id)) {
			bp = findBreakpointById(id);
			if (bp.Get()) {
				// OK
				foundValidIds = true;
			}
			else {
				writeErrorMessage(cmd.requestId, std::wstring(L"Breakpoint not found: ") + cmd.unnamedValues[i]);
				foundErrors = true;
			}
		}
		else {
			writeErrorMessage(cmd.requestId, std::wstring(L"Invalid breakpoint number: ") + cmd.unnamedValues[i]);
			foundErrors = true;
		}
	}
	if (foundErrors)
		return;
	if (!foundValidIds) {
		writeErrorMessage(cmd.requestId, std::wstring(L"No breakpoints to delete"));
		return;
	}

	for (unsigned i = 0; i < cmd.unnamedValues.size(); i++) {
		uint64_t id;
		BreakpointInfoRef bp;
		if (toUlong(cmd.unnamedValues[i], id)) {
			bp = findBreakpointById(id);
			if (bp.Get()) {
				// delete the pending breakpoint, not only its bound one: a pending breakpoint left
				// in the engine sends an error event when a module it was bound to is unloaded and
				// no bound breakpoint is left. It also deletes its bound breakpoints, and works for
				// a breakpoint that isn't bound yet. The engine is called without _bpGuard.
				IDebugPendingBreakpoint2 * pPendingBP = NULL;
				{
					TimeCheckedGuardedArea guard(_bpGuard, "breakpoints");
					pPendingBP = bp->getPendingBreakpoint();
				}
				if (pPendingBP && FAILED(pPendingBP->Delete())) {
					CRLog::error("Failed to delete breakpoint");
				}
				TimeCheckedGuardedArea guard(_bpGuard, "breakpoints");
				_breakpointList.removeItem(bp);
			}
		}
	}
	writeResultMessage(cmd.requestId, L"done");
}

void Debugger::createDeferredBreakpoints() {
	std::vector<BreakpointInfoRef> deferred;
	{
		TimeCheckedGuardedArea guard(_bpGuard, "breakpoints");
		for (size_t i = 0; i < _breakpointList.size(); i++) {
			if (!_breakpointList[i]->getPendingBreakpoint())
				deferred.push_back(_breakpointList[i]);
		}
	}
	for (size_t i = 0; i < deferred.size(); i++) {
		BreakpointInfoRef & bp = deferred[i];
		// without _bpGuard: it calls the engine. No event finds bp before setPending, so only this
		// thread uses it.
		IDebugPendingBreakpoint2 * pPendingBP = NULL;
		if (FAILED(_engine->CreatePendingBreakpoint(bp.Get(), &pPendingBP))) {
			CRLog::error("Failed to create breakpoint %d", (int)bp->id);
			continue;
		}
		{
			TimeCheckedGuardedArea guard(_bpGuard, "breakpoints");
			bp->setPending(pPendingBP);
		}
		// a bound event reports it with =breakpoint-modified; after an error it stays pending
		bp->bind();
	}
}

// called to handle breakpoint command
void Debugger::handleBreakpointInsertCommand(MICommand & cmd) {
	if (_stopped) {
		writeErrorMessage(cmd.requestId, L"Application is stopped");
		return;
	}
	//writeDebuggerMessage(cmd.dumpCommand());
	BreakpointInfoRef bp = new BreakpointInfo();
	bp->fromCommand(cmd);
	//writeDebuggerMessage(bp->dumpParams());
	CRLog::debug("new breakpoint cmd: %s", toUtf8z(cmd.dumpCommand()));
	CRLog::debug("new breakpoint params: %s", toUtf8z(bp->dumpParams()));
	if (bp->validateParameters()) {
		if (bp->pending && !_loadCalled) {
			// -f before the program is launched: the engine sends a breakpoint's events to the
			// callback it has when the breakpoint is created, and it gets one only at the launch.
			// The engine breakpoint is created after the launch (createDeferredBreakpoints).
			TimeCheckedGuardedArea guard(_bpGuard, "breakpoints");
			_breakpointList.addItem(bp);
			bp->assignId();
			WstringBuffer buf;
			buf.appendUlongIfNonEmpty(cmd.requestId);
			buf.append(L"^done,bkpt=");
			bp->printBreakpointInfo(buf);
			writeStdout(buf.wstr());
			return;
		}
		// not in the list yet: no event finds it, so no lock is needed until it is added
		IDebugPendingBreakpoint2 * pPendingBP = NULL;
		HRESULT hr = _engine->CreatePendingBreakpoint(bp.Get(), &pPendingBP);
		if (FAILED(hr)) {
			writeErrorMessage(cmd.requestId, std::wstring(L"Failed to add breakpoint"));
			return;
		}
		bp->setPending(pPendingBP);
		{
			TimeCheckedGuardedArea guard(_bpGuard, "breakpoints");
			// events report nothing for it until this command has written its result
			bp->inserting = true;
			_breakpointList.addItem(bp);
		}
		// the engine sends the bound or error event from Bind(), on this thread
		bool bindRequested = bp->bind();
		std::wstring error;
		{
			TimeCheckedGuardedArea guard(_bpGuard, "breakpoints");
			// not bound: an error, unless -f asked for a pending breakpoint, which binds when a
			// module with its code is loaded
			if (bp->bound || (bp->pending && bindRequested)) {
				bp->inserting = false;
				bp->assignId();
				WstringBuffer buf;
				buf.appendUlongIfNonEmpty(cmd.requestId);
				buf.append(L"^done,bkpt=");
				bp->printBreakpointInfo(buf);
				writeStdout(buf.wstr());
				return;
			}
			_breakpointList.removeItem(bp);
			error = bp->errorMessage.empty() ? std::wstring(L"Failed to bind breakpoint") : bp->errorMessage;
		}
		// delete it in the engine too, else it would still bind later
		if (FAILED(pPendingBP->Delete())) {
			CRLog::error("Failed to delete breakpoint");
		}
		writeErrorMessage(cmd.requestId, error);
	}
	else {
		writeErrorMessage(cmd.requestId, L"Invalid breakpoint parameters");
	}
}

/// called when ctrl+c or ctrl+break is called
void Debugger::onCtrlBreak() {
	CRLog::info("Ctrl+Break is pressed");
	causeBreak();
}

// load executable
bool Debugger::load(uint64_t requestId, bool synchronous) {
	if (!params.hasExecutableSpecified()) {
		writeErrorMessage(requestId, std::wstring(L"Executable file not specified. Use file or exec-file"));
		return false;
	}
	writeDebuggerMessage(std::wstring(L"Starting program: ") + params.exename);
	if (!fileExists(params.exename)) {
		writeErrorMessage(requestId, std::wstring(L"Executable file not found: ") + params.exename);
		return false;
	}
	std::wstring arguments = params.argumentsText();

	HRESULT hr = _engine->Launch(
		params.exename.c_str(), //LPCOLESTR             pszExe,
		arguments.empty() ? NULL : arguments.c_str(), //LPCOLESTR             pszArgs,
		params.dir.c_str(), //LPCOLESTR             pszDir,
		params.tty.c_str()
		);
	if (FAILED(hr)) {
		writeErrorMessage(requestId, std::wstring(L"Failed to start debugging of ") + params.exename);
		return false;
	}
	else {
		_loadCalled = true;
		if (synchronous) {
			CRLog::info("Waiting for load completion");
			for (;;) {
				Sleep(10);
				if (_loaded || _stopped)
					break;
			}
			if (_loaded) {
				// after the load: while it runs, the engine's debug thread handles the module loads,
				// and binding from this thread could deadlock with it
				createDeferredBreakpoints();
				writeDebuggerMessage(std::wstring(L"Loaded."));
			}
		}
	}
	return true;
}

int Debugger::enterCommandLoop() {
	CRLog::info("Entering command loop");
	CRLog::info("Mode: %s", _cmdinput.inConsole() ? "Console" : "Stream");
	writeStdout(L"=thread-group-added,id=\"i1\"");
	if (params.miMode && !params.silent) {
		writeStdout(L"~\"" VERSION_STRING L"\\n\"");
		writeStdout(L"~\"" VERSION_EXPLANATION_STRING L"\\n\"");
	}
	if (!params.miMode && !params.silent) {

		// some software detect GDB by "GNU gdb..." line
		writeStdout(VERSION_STRING);
		writeStdout(VERSION_EXPLANATION_STRING);
		writeStdout(L"This is text (gdb MI) interface for Mago debugger: https://github.com/rainers/mago");
		writeStdout(L"Mago-MI project page: https://github.com/buggins/mago");

		writeStdout(L"Developer: Vadim Lopatin <" L"coolreader.org" /* anti */ L"@" /* spam */ L"gmail.com>");
		writeStdout(L"Supports subset of GDB commands. Type help to see list of available commands.");

	}
	else if (params.miMode && !params.silent) {
		// some software detect GDB by "GNU gdb..." line
		//writeDebuggerMessage(L"GNU gdb compatible debugger mago-mi " MAGO_MI_VERSION L"\n");

	}
	if (params.hasExecutableSpecified()) {
		load();
	}

	while (!_cmdinput.isClosed() && !_quitRequested) {
		//if (_entryPointContinuePending) {
		//	CRLog::debug("_entryPointContinuePending: calling resume()");
		//	_entryPointContinuePending = false;
		//	resume();
		//}
		//CRLog::trace("before poll");
		_cmdinput.poll();
		//CRLog::trace("after poll");
		if (_entryPointContinuePending) {
			CRLog::debug("_entryPointContinuePending: calling resume()");
			_entryPointContinuePending = false;
			resume();
		}
	}
	CRLog::info("Debugger shutdown");
	CRLog::info("Exiting");
	return 0;
}

// start execution
bool Debugger::run(uint64_t requestId) {
	if (!_loadCalled) {
		writeErrorMessage(requestId, std::wstring(L"Executable is not specified. Use file or exec-file command."));
		return false;
	}
	if (_started) {
		writeErrorMessage(requestId, std::wstring(L"Process is already started"));
		return false;
	}
	if (_stopped) {
		writeErrorMessage(requestId, std::wstring(L"Process is finished"));
		return false;
	}
	//if (FAILED(_engine->ResumeProcess())) {
	//	writeErrorMessage(requestId, std::wstring(L"Failed to start process"));
	//	_stopped = true;
	//	return false;
	//}
	if (!_loaded || !_pProgram) {
		writeErrorMessage(requestId, std::wstring(L"Process is not loaded"));
		return false;
	}
	_started = true;
	writeStdout(L"=thread-group-started,id=\"i1\",pid=\"123\""); // TODO: proper PID
	writeStdout(L"=thread-created,id=\"%d\",group-id=\"i1\"", getThreadId(NULL));
	if (!resume(requestId, 0, true))
		return false;
	writeStdout(L"(gdb) "); // TODO: proper PID
	return true;
}

// resume paused execution (continue)
bool Debugger::resume(uint64_t requestId, DWORD threadId, bool reportRunning) {
	CRLog::trace("Debugger::resume()");
	if (!_loaded) {
		writeErrorMessage(requestId, std::wstring(L"Process is not loaded"));
		return false;
	}
	if (!_started) {
		writeErrorMessage(requestId, std::wstring(L"Process is not started"));
		return false;
	}
	if (_stopped) {
		writeErrorMessage(requestId, std::wstring(L"Process is finished"));
		return false;
	}
	if (!_paused) {
		writeErrorMessage(requestId, std::wstring(L"Process is already running"));
		return false;
	}
	if (!_pProgram) {
		writeErrorMessage(requestId, std::wstring(L"Process is not started"));
		return false;
	}
	IDebugThread2 * pThread = findThreadById(threadId);
	CRLog::trace("Debugger::resume() : calling pProgram->Continue");
	setRunning(requestId, reportRunning);
	if (FAILED(_pProgram->Continue(pThread))) {
		runFailed(requestId, pThread, L"Failed to continue process");
		return false;
	}
	return true;
}

// marks the program running, and with report tells the client, before the engine runs it: the stop event comes on
// the engine's thread and may arrive before Continue or Step returns; it must be neither overwritten nor reported
// before ^running
void Debugger::setRunning(uint64_t requestId, bool report) {
	_paused = false;
	_cmdinput.enable(false);
	if (report && params.miMode) {
		writeResultMessage(requestId, L"running", NULL, '^');
		writeResultMessage(UNSPECIFIED_REQUEST_ID, L"running,thread-id=\"all\"", NULL, '*');
	}
}

// the engine didn't run the program after setRunning(): back at the stop
void Debugger::runFailed(uint64_t requestId, IDebugThread2 * pThread, const wchar_t * error) {
	if (!params.miMode) {
		_paused = true;
		_cmdinput.enable(true);
		writeErrorMessage(requestId, std::wstring(error));
		return;
	}
	// the client was told the program runs (^running from this command, or *running from -exec-run before the
	// continue after the entry point): the error as a log line, then a stop
	writeStringMessage('&', std::wstring(error) + L"\n");
	if (!pThread)
		pThread = _pThread;
	if (pThread) {
		paused(pThread, PAUSED_AFTER_FAILED_RUN);
		return;
	}
	_paused = true;
	writeStdout(L"*stopped,reason=\"end-stepping-range\",stopped-threads=\"all\"");
	_cmdinput.enable(true);
}

/// stop program execution
bool Debugger::stop(uint64_t requestId) {
	if (FAILED(_pProgram->Terminate())) {
		writeErrorMessage(requestId, std::wstring(L"Failed to terminate process"));
		return false;
	}
	writeResultMessage(requestId, L"done");
	return true;
}

// break program if running
bool Debugger::causeBreak(uint64_t requestId) {
	if (!_started || !_loaded || _paused || !_pProgram) {
		if (requestId != UNSPECIFIED_REQUEST_ID)
			writeErrorMessage(requestId, std::wstring(L"Cannot break: program is not running"));
		return false;
	}
	if (FAILED(_pProgram->CauseBreak())) {
		writeErrorMessage(requestId, std::wstring(L"Failed to break program"));
		return false;
	}
	_paused = true;
	return true;
}

// find current program's thread by id
IDebugThread2 * Debugger::findThreadById(DWORD threadId) {
	if (!threadId) {
		if (_paused)
			return _pThread;
		return NULL;
	}

	IDebugThread2 * res = NULL;
	if (!_pProgram) {
		CRLog::warn("Cannot find thread: no current program");
		return NULL;
	}
	IEnumDebugThreads2* pThreadList = NULL;
	if (FAILED(_pProgram->EnumThreads(&pThreadList)) || !pThreadList) {
		CRLog::error("Cannot find thread: cannot enum threads");
		return NULL;
	}
	ULONG count = 0;
	if (FAILED(pThreadList->GetCount(&count))) {
		CRLog::error("Cannot find thread: cannot enum threads");
		pThreadList->Release();
		return NULL;
	}
	for (ULONG i = 0; i < count; i++) {
		IDebugThread2 * thread = NULL;
		ULONG fetched = 0;
		if (FAILED(pThreadList->Next(1, &thread, &fetched)) || fetched != 1 || !thread) {
			break;
		}
		DWORD id = 0;
		if (SUCCEEDED(thread->GetThreadId(&id))) {
			if (id == threadId || (threadId == 0 && count == 1)) {
				thread->Release();
				res = thread;
				break;
			}
		}
		thread->Release();
	}
	pThreadList->Release();
	return res;
}

void Debugger::paused(IDebugThread2 * pThread, PauseReason reason, uint64_t requestId, BreakpointInfo * bp) {
	_paused = true;
	_pThread = pThread;
	StackFrameInfo frameInfo;
	DWORD threadId = getThreadId(pThread);
	bool hasContext = getThreadFrameContext(pThread, &frameInfo) == 1;


	WstringBuffer buf;
	buf.append(L"=thread-selected");
	buf.appendUlongParamAsString(L"id", threadId);
	writeStdout(buf.wstr());

	buf.reset();
	buf.appendUlongIfNonEmpty(requestId);
	buf.append(L"*stopped");
	std::wstring reasonName;
	switch (reason) {
	case PAUSED_BY_BREAKPOINT:
	case PAUSED_BY_ENTRY_POINT_REACHED:
	case PAUSED_BY_LOAD_COMPLETED:
		reasonName = L"breakpoint-hit";
		break;
	case PAUSED_BY_STEP_COMPLETED:
		reasonName = L"end-stepping-range";
		break;
	case PAUSED_BY_EXCEPTION:
	case PAUSED_BY_BREAK:
		reasonName = L"signal-received";
		break;
	case PAUSED_AFTER_FAILED_RUN:
		reasonName = L"end-stepping-range"; // clients take it for a pause at the current line
		break;
	}
	if (!reasonName.empty()) {
		buf.append(L",reason=");
		buf.appendStringLiteral(reasonName);
	}
	if (reason == PAUSED_BY_EXCEPTION) {
		buf.appendStringParam(L"signal-name", _exceptionName, ',');
		buf.appendStringParam(L"signal-meaning", L"Unknown", ',');
		buf.appendStringParam(L"signal-description", _exceptionDescription, ',');
		buf.appendUlongParamAsString(L"signal-code", _exceptionCode, ',');
	}
	if (reason == PAUSED_BY_BREAKPOINT && bp) {
		bool temporary;
		uint64_t id;
		{
			TimeCheckedGuardedArea guard(_bpGuard, "breakpoints");
			temporary = bp->temporary;
			id = bp->id;
		}
		buf.appendStringParam(L"disp", std::wstring(temporary ? L"del" : L"keep"));
		buf.appendUlongParamAsString(L"bkptno", id);
	}
	if (hasContext) {
		buf.append(L",frame=");
		frameInfo.dumpMIFrame(buf);
	}

	buf.appendUlongParamAsString(L"thread-id", threadId, ',');
	buf.appendStringParam(L"stopped-threads", std::wstring(L"all"), ',');
	buf.appendStringParam(L"core", std::wstring(L"1"), ',');
	writeStdout(buf.wstr());
	_cmdinput.enable(true);
}


// returns stack frame if found
IDebugStackFrame2 * Debugger::getStackFrame(DWORD threadId, unsigned frameIndex) {
	if (!_paused || _stopped) {
		return NULL;
	}
	IDebugThread2 * pThread = findThreadById(threadId);
	if (!pThread)
		return NULL;
	return getStackFrame(pThread, frameIndex);
}

// returns stack frame if found
IDebugStackFrame2 * Debugger::getStackFrame(IDebugThread2 * pThread, unsigned frameIndex, ULONG * frameCount) {
	if (!_paused || _stopped || !pThread) {
		return NULL;
	}
	IEnumDebugFrameInfo2* pFrames = NULL;
	// only the frame objects are needed: formatting names and arguments takes time
	if (FAILED(pThread->EnumFrameInfo(FIF_FRAME, 10, &pFrames))) {
		CRLog::error("cannot get thread frame enum");
		return false;
	}
	ULONG count = 0;
	pFrames->GetCount(&count);
	if (frameCount)
		*frameCount = count;
	for (ULONG i = 0; i < count; i++) {
		FRAMEINFO frame;
		memset(&frame, 0, sizeof(FRAMEINFO));
		ULONG fetched = 0;
		if (FAILED(pFrames->Next(1, &frame, &fetched)) || fetched != 1)
			break;
		if (i != frameIndex) {
			if (frame.m_pFrame)
				frame.m_pFrame->Release();
			continue;
		}
		if (frame.m_pFrame) {
			pFrames->Release();
			return frame.m_pFrame;
		}
	}
	pFrames->Release();
	return NULL;
}

// retrieves list of local variables from debug frame
bool Debugger::getLocalVariables(IDebugStackFrame2 * frame, LocalVariableList &list, bool includeArgs) {
	UNREFERENCED_PARAMETER(includeArgs);
	if (!frame)
		return NULL;
	ULONG count = 0;
	IEnumDebugPropertyInfo2* pEnum = NULL;
	if (SUCCEEDED(frame->EnumProperties(DEBUGPROP_INFO_FULLNAME | DEBUGPROP_INFO_NAME | DEBUGPROP_INFO_TYPE | DEBUGPROP_INFO_VALUE | DEBUGPROP_INFO_ATTRIB | DEBUGPROP_INFO_VALUE_AUTOEXPAND,
		10, guidFilterAllLocalsPlusArgs, 1000, &count, &pEnum)) && pEnum) { //guidFilterAllLocals
		// get info
		for (unsigned i = 0; i < count; i++) {
			ULONG fetched = 0;
			DEBUG_PROPERTY_INFO prop;
			memset(&prop, 0, sizeof(prop));
			if (SUCCEEDED(pEnum->Next(1, &prop, &fetched)) && fetched == 1) {
				LocalVariableInfoRef item = new LocalVariableInfo();
				if (prop.dwFields & DEBUGPROP_INFO_FULLNAME)
					item->varFullName = fromBSTR(prop.bstrFullName);
				if (prop.dwFields & DEBUGPROP_INFO_NAME)
					item->varName = fromBSTR(prop.bstrName);
				if (prop.dwFields & DEBUGPROP_INFO_TYPE)
					item->varType = fromBSTR(prop.bstrType);
				if (prop.dwFields & DEBUGPROP_INFO_VALUE)
					item->varValue = fromBSTR(prop.bstrValue);
				if (prop.dwFields & DEBUGPROP_INFO_ATTRIB) {
					if (prop.dwAttrib & DBG_ATTRIB_OBJ_IS_EXPANDABLE)
						item->expandable = true;
					if (prop.dwAttrib & DBG_ATTRIB_VALUE_READONLY)
						item->readonly = true;
				}
				list.push_back(item);
			}
		}
	}
	if (pEnum)
		pEnum->Release();
	frame->Release();
	return true;
}

// gets thread frame contexts
unsigned Debugger::getThreadFrameContext(IDebugThread2 * pThread, StackFrameInfo * frameInfo, unsigned minFrame, unsigned maxFrame) {
	if (!_paused || _stopped || !pThread) {
		return false;
	}
	if (maxFrame < minFrame) {
		CRLog::error("getThreadFrameContext -- invalid frame range");
		return false;
	}
	IEnumDebugFrameInfo2* pFrames = NULL;
	if (FAILED(pThread->EnumFrameInfo(FIF_FUNCNAME | FIF_RETURNTYPE | FIF_ARGS | FIF_DEBUG_MODULEP | FIF_DEBUGINFO | FIF_MODULE | FIF_FRAME, 10, &pFrames))) {
		CRLog::error("cannot get thread frame enum");
		return false;
	}
	unsigned outIndex = 0;
	ULONG count = 0;
	pFrames->GetCount(&count);
	for (ULONG i = 0; i < count; i++) {
		FRAMEINFO frame;
		memset(&frame, 0, sizeof(FRAMEINFO));
		ULONG fetched = 0;
		if (FAILED(pFrames->Next(1, &frame, &fetched)) || fetched != 1)
			break;
		if (i < minFrame)
			continue;
		if (i > maxFrame)
			break;
		if (frame.m_pFrame) {
			IDebugCodeContext2 * pCodeContext = NULL;
			IDebugDocumentContext2 * pDocumentContext = NULL;
			//IDebugMemoryContext2 * pMemoryContext = NULL;
			frame.m_pFrame->GetCodeContext(&pCodeContext);
			frame.m_pFrame->GetDocumentContext(&pDocumentContext);
			CONTEXT_INFO contextInfo;
			memset(&contextInfo, 0, sizeof(CONTEXT_INFO));
			frameInfo[outIndex].frameIndex = i;
			if (pCodeContext)
				pCodeContext->GetInfo(CIF_ALLFIELDS, &contextInfo);
			if (contextInfo.bstrAddress)
				frameInfo[outIndex].address = contextInfo.bstrAddress;
			if (contextInfo.bstrFunction && contextInfo.bstrAddressOffset)
				frameInfo[outIndex].functionName = std::wstring(contextInfo.bstrFunction) + std::wstring(contextInfo.bstrAddressOffset);
			else if (contextInfo.bstrFunction)
				frameInfo[outIndex].functionName = contextInfo.bstrFunction;
			if (contextInfo.bstrModuleUrl)
				frameInfo[outIndex].moduleName = contextInfo.bstrModuleUrl;
			frameInfo[outIndex].sourceLine = contextInfo.posFunctionOffset.dwLine;
			frameInfo[outIndex].sourceColumn = contextInfo.posFunctionOffset.dwColumn;
			TEXT_POSITION srcBegin, srcEnd;
			memset(&srcBegin, 0, sizeof(srcBegin));
			memset(&srcEnd, 0, sizeof(srcEnd));
			TEXT_POSITION stmtBegin, stmtEnd;
			memset(&stmtBegin, 0, sizeof(stmtBegin));
			memset(&stmtEnd, 0, sizeof(stmtEnd));
			if (pDocumentContext) {
				if (SUCCEEDED(pDocumentContext->GetSourceRange(&srcBegin, &srcEnd))) {
					if (srcBegin.dwLine)
						frameInfo[outIndex].sourceLine = srcBegin.dwLine + 1;
					//srcBegin.dwLine;
					//srcBegin.dwColumn;
				}
				if (SUCCEEDED(pDocumentContext->GetStatementRange(&stmtBegin, &stmtEnd))) {
					if (stmtBegin.dwLine)
						frameInfo[outIndex].sourceLine = stmtBegin.dwLine + 1;

					//srcBegin.dwLine;
					//srcBegin.dwColumn;
				}
				BSTR pFileName = NULL;
				BSTR pBaseName = NULL;
				pDocumentContext->GetName(GN_FILENAME, &pFileName);
				pDocumentContext->GetName(GN_BASENAME, &pBaseName);
				if (pFileName) { frameInfo[outIndex].sourceFileName = pFileName; SysFreeString(pFileName); }
				if (pBaseName) { frameInfo[outIndex].sourceBaseName = pBaseName; SysFreeString(pBaseName); }
			}
			if (pDocumentContext)
				pDocumentContext->Release();
			if (pCodeContext)
				pCodeContext->Release();
			outIndex++;
		}
	}
	pFrames->Release();
	return outIndex;
}

// step paused program
bool Debugger::step(STEPKIND stepKind, STEPUNIT stepUnit, DWORD threadId, uint64_t requestId) {
	if (!_started || !_loaded || !_pProgram) {
		writeErrorMessage(requestId, std::wstring(L"Cannot step: program is not running"));
		return false;
	}
	if (!_paused) {
		writeErrorMessage(requestId, std::wstring(L"Cannot step: program is not stopped"));
		return false;
	}
	IDebugThread2 * pThread = findThreadById(threadId);
	return stepInternal(stepKind, stepUnit, pThread, requestId);
}

// step paused program
bool Debugger::stepInternal(STEPKIND stepKind, STEPUNIT stepUnit, IDebugThread2 * pThread, uint64_t requestId) {
	CRLog::trace("Debugger::step(kind=%d, unit=%d", stepKind, stepUnit);
	if (!_started || !_loaded || !_pProgram) {
		if (requestId != UNSPECIFIED_REQUEST_ID)
			writeErrorMessage(requestId, std::wstring(L"Cannot step: program is not running"));
		return false;
	}
	if (!_paused) {
		writeErrorMessage(requestId, std::wstring(L"Cannot step: program is not stopped"));
		return false;
	}
	if (!pThread)
		pThread = _pThread;
	if (!pThread) {
		writeErrorMessage(requestId, std::wstring(L"Cannot step: thread is not specified"));
		return false;
	}
	setRunning(requestId, true);
	if (FAILED(_pProgram->Step(pThread, stepKind, stepUnit))) {
		runFailed(requestId, pThread, L"Step failed");
		return false;
	}
	return true;
}

#undef DUMP_EVENT
#define DUMP_EVENT(x) \
	if (_verbose) \
		writeDebuggerMessage(std::wstring(L#x)); \
	else \
		CRLog::info(#x);



HRESULT Debugger::OnDebugEngineCreated(IDebugEngine2 *pEngine,
	IDebugProcess2 *pProcess,
	IDebugProgram2 *pProgram,
	IDebugThread2 *pThread,
	IDebugEngineCreateEvent2 * pEvent) 
{
	UNUSED_EVENT_PARAMS;
	if (_verbose)
		writeDebuggerMessage(std::wstring(L"Debug engine created"));
	else
		CRLog::info("Debug engine created");
	return S_OK;
}
HRESULT Debugger::OnDebugProgramCreated(IDebugEngine2 *pEngine,
	IDebugProcess2 *pProcess,
	IDebugProgram2 *pProgram,
	IDebugThread2 *pThread,
	IDebugProgramCreateEvent2 * pEvent) 
{
	UNUSED_EVENT_PARAMS;
	_pProcess = pProcess;
	_pProgram = pProgram;
	//writeStdout(L"=thread-group-added,id=\"i1\"");
	CRLog::info("Program created");
	return S_OK;
}

HRESULT Debugger::OnDebugProgramDestroy(IDebugEngine2 *pEngine,
	IDebugProcess2 *pProcess,
	IDebugProgram2 *pProgram,
	IDebugThread2 *pThread,
	IDebugProgramDestroyEvent2 * pEvent) 
{
	UNUSED_EVENT_PARAMS;
	DWORD exitCode = 0;
	pEvent->GetExitCode(&exitCode);
	writeStdout(L"=thread-group-exited,id=\"i1\",exit-code=\"%d\"", exitCode);
	writeStdout(L"*stopped,reason=\"exited-normally\"", exitCode);
	_stopped = true;
	CRLog::info("Program destroyed");
	_cmdinput.enable(true);
	return S_OK;
}

HRESULT Debugger::OnDebugLoadComplete(IDebugEngine2 *pEngine,
	IDebugProcess2 *pProcess,
	IDebugProgram2 *pProgram,
	IDebugThread2 *pThread,
	IDebugLoadCompleteEvent2 * pEvent) 
{
	UNUSED_EVENT_PARAMS;
	_loaded = true;
	_pThread = pThread;
	_paused = true;
	//paused(pThread, PAUSED_BY_LOAD_COMPLETED);
	if (_verbose)
		writeDebuggerMessage(std::wstring(L"Load complete"));
	else
		CRLog::info("Load complete");
	return S_OK;
}
HRESULT Debugger::OnDebugEntryPoint(IDebugEngine2 *pEngine,
	IDebugProcess2 *pProcess,
	IDebugProgram2 *pProgram,
	IDebugThread2 *pThread,
	IDebugEntryPointEvent2 * pEvent) 
{
	UNUSED_EVENT_PARAMS;
	_pThread = pThread;
	_loaded = true;
	if (_verbose)
		writeDebuggerMessage(std::wstring(L"Entry point"));
	else
		CRLog::info("Entry point");
	if (params.stopOnEntry) {
		paused(pThread, PAUSED_BY_ENTRY_POINT_REACHED);
	}
	else {
		_paused = true;
		_entryPointContinuePending = true;
		CRLog::info("Will continue on next poll - setting _entryPointContinuePending");
		//resume();
	}
	return S_OK;
}

HRESULT Debugger::OnDebugThreadCreate(IDebugEngine2 *pEngine,
	IDebugProcess2 *pProcess,
	IDebugProgram2 *pProgram,
	IDebugThread2 *pThread,
	IDebugThreadCreateEvent2 * pEvent) 
{
	UNUSED_EVENT_PARAMS;
	//writeStdout(L"=thread-created,id=\"%d\",group-id=\"i1\"", getThreadId(pThread));
	if (_verbose)
		writeDebuggerMessage(std::wstring(L"Thread created"));
	else
		CRLog::info("Thread created");
	DWORD threadId = getThreadId(pThread);
	if (_started)
		writeStdout(L"=thread-created,id=\"%d\",group-id=\"i1\"", threadId);
	return S_OK;
}


HRESULT Debugger::OnDebugThreadDestroy(IDebugEngine2 *pEngine,
	IDebugProcess2 *pProcess,
	IDebugProgram2 *pProgram,
	IDebugThread2 *pThread,
	IDebugThreadDestroyEvent2 * pEvent)
{
	UNUSED_EVENT_PARAMS;
	writeStdout(L"=thread-exited,id=\"%d\",group-id=\"i1\"", getThreadId(pThread));
	if (_verbose)
		writeDebuggerMessage(std::wstring(L"Thread destroyed"));
	else
		CRLog::info("Thread destroyed");
	return S_OK;
}

HRESULT Debugger::OnDebugStepComplete(IDebugEngine2 *pEngine,
	IDebugProcess2 *pProcess,
	IDebugProgram2 *pProgram,
	IDebugThread2 *pThread,
	IDebugStepCompleteEvent2 * pEvent) 
{
	UNUSED_EVENT_PARAMS;
	_pThread = pThread;
	paused(pThread, PAUSED_BY_STEP_COMPLETED);
	DUMP_EVENT(OnDebugStepComplete);
	return S_OK;
}
HRESULT Debugger::OnDebugBreak(IDebugEngine2 *pEngine,
	IDebugProcess2 *pProcess,
	IDebugProgram2 *pProgram,
	IDebugThread2 *pThread,
	IDebugBreakEvent2 * pEvent) 
{
	UNUSED_EVENT_PARAMS;
	_pThread = pThread;
	DUMP_EVENT(OnDebugBreak);
	return S_OK;
}

HRESULT Debugger::OnDebugOutputString(IDebugEngine2 *pEngine,
	IDebugProcess2 *pProcess,
	IDebugProgram2 *pProgram,
	IDebugThread2 *pThread,
	IDebugOutputStringEvent2 * pEvent) 
{
	UNUSED_EVENT_PARAMS;
	DUMP_EVENT(OnDebugOutputString);
	return S_OK;
}

std::wstring getModuleName(IDebugModule2 * pModule) {
	if (!pModule)
		return std::wstring();
	MODULE_INFO info;
	pModule->GetInfo(MIF_NAME, &info);
	std::wstring res = std::wstring(info.m_bstrName);
	SysFreeString(info.m_bstrName);
	return res;
}

HRESULT Debugger::OnDebugModuleLoad(IDebugEngine2 *pEngine,
	IDebugProcess2 *pProcess,
	IDebugProgram2 *pProgram,
	IDebugThread2 *pThread,
	IDebugModuleLoadEvent2 * pEvent) 
{
	UNUSED_EVENT_PARAMS;
	//DUMP_EVENT(OnDebugModuleLoad);
	IDebugModule2 * pModule = NULL;
	BOOL pbLoad = FALSE;
	pEvent->GetModule(&pModule, NULL, &pbLoad);
	std::wstring moduleName = getModuleName(pModule);
	//writeStdout(L"=library-loaded,id=\"%s\",target-name=\"%s\",host-name=\"%s\",symbols-loaded=\"0\",thread-group-id=\"i1\"", 
	//	moduleName.c_str(), moduleName.c_str(), moduleName.c_str());
	pModule->Release();
	return S_OK;
}

HRESULT Debugger::OnDebugSymbolSearch(IDebugEngine2 *pEngine,
	IDebugProcess2 *pProcess,
	IDebugProgram2 *pProgram,
	IDebugThread2 *pThread,
	IDebugSymbolSearchEvent2 * pEvent) 
{
	UNUSED_EVENT_PARAMS;
	//DUMP_EVENT(OnDebugSymbolSearch);

	IDebugModule3 * pModule = NULL;
	MODULE_INFO_FLAGS dwModuleInfoFlags = 0;
	pEvent->GetSymbolSearchInfo(&pModule, NULL, &dwModuleInfoFlags);
	bool loaded = dwModuleInfoFlags & MIF_SYMBOLS_LOADED;
	std::wstring moduleName = getModuleName(pModule);
	writeStdout(L"=library-loaded,id=\"%s\",target-name=\"%s\",host-name=\"%s\",symbols-loaded=\"%d\",thread-group-id=\"i1\"",
		moduleName.c_str(), moduleName.c_str(), moduleName.c_str(),
		loaded ? 1 : 0
		);
	pModule->Release();
	return S_OK;
}
HRESULT Debugger::OnDebugBreakpoint(IDebugEngine2 *pEngine,
	IDebugProcess2 *pProcess,
	IDebugProgram2 *pProgram,
	IDebugThread2 *pThread,
	IDebugBreakpointEvent2 * pEvent) 
{
	UNUSED_EVENT_PARAMS;
	DUMP_EVENT(OnDebugBreakpoint);
	_pThread = pThread;
	BreakpointInfoRef bp;
	IEnumDebugBoundBreakpoints2 * pEnum = NULL;
	if (SUCCEEDED(pEvent->EnumBreakpoints(&pEnum))) {
		ULONG count = 0;
		if (SUCCEEDED(pEnum->GetCount(&count)) && count > 0) {
			IDebugBoundBreakpoint2 * pBoundBP = NULL;
			ULONG fetched = 0;
			if (SUCCEEDED(pEnum->Next(1, &pBoundBP, &fetched)) && fetched == 1) {
				TimeCheckedGuardedArea guard(_bpGuard, "breakpoints");
				bp = _breakpointList.findByBoundBreakpoint(pBoundBP);
				pBoundBP->Release();
			}
		}
		pEnum->Release();
	}
	if (!bp.Get()) {
		CRLog::warn("OnDebugBreakpoint: Breakpoint not found");
	}
	paused(pThread, PAUSED_BY_BREAKPOINT, UNSPECIFIED_REQUEST_ID, bp.Get());
	return S_OK;
}

/// the address, function and line shown for a breakpoint, from one of its bound breakpoints
struct BoundLocation {
	std::wstring address;
	std::wstring functionName;
	std::wstring moduleName;
	int line = 0;
};

/// reads a bound breakpoint's location; it calls the engine, so not under _bpGuard
static BoundLocation getBoundLocation(IDebugBoundBreakpoint2 * boundBp) {
	BoundLocation loc;
	IDebugBreakpointResolution2 * pBPResolution = NULL;
	if (FAILED(boundBp->GetBreakpointResolution(&pBPResolution))) {
		CRLog::error("no breakpoint resolution");
		return loc;
	}
	BP_TYPE bpType;
	pBPResolution->GetBreakpointType(&bpType);
	BP_RESOLUTION_INFO bpResolutionInfo;
	memset(&bpResolutionInfo, 0, sizeof(bpResolutionInfo));
	if (FAILED(pBPResolution->GetResolutionInfo(BPRESI_BPRESLOCATION, &bpResolutionInfo))) {
		CRLog::error("failed to get breakpoint resolution info");
		pBPResolution->Release();
		return loc;
	}
	IDebugCodeContext2* context = bpResolutionInfo.bpResLocation.bpResLocation.bpresCode.pCodeContext;
	if (context) {
		IDebugDocumentContext2 * pSrcCtxt = NULL;
		if (SUCCEEDED(context->GetDocumentContext(&pSrcCtxt))) {
			IDebugDocument2 * pDoc = NULL;
			if (SUCCEEDED(pSrcCtxt->GetDocument(&pDoc))) {
				BSTR fname = NULL;
				BSTR fullfname = NULL;
				pDoc->GetName(GN_FILENAME, &fullfname);
				pDoc->GetName(GN_BASENAME, &fname);
				if (fullfname) SysFreeString(fullfname);
				if (fname) SysFreeString(fname);
				pDoc->Release();
			}
			TEXT_POSITION beginPos, endPos;
			if (SUCCEEDED(pSrcCtxt->GetSourceRange(&beginPos, &endPos))) {
				loc.line = beginPos.dwLine + 1;
				CRLog::debug("Breakpoint bound to line %d", beginPos.dwLine);
			}
			BSTR debugCodeContextName = NULL;
			context->GetName(&debugCodeContextName);
			if (debugCodeContextName) {
				SysFreeString(debugCodeContextName);
			}
			BSTR pSrcName = NULL;
			context->GetName(&pSrcName);
			if (pSrcName) {
				SysFreeString(pSrcName);
			}
			pSrcCtxt->Release();
		}
		CONTEXT_INFO info;
		memset(&info, 0, sizeof(info));
		if (SUCCEEDED(context->GetInfo(CIF_ALLFIELDS, &info))) {
			//int fnLine = info.posFunctionOffset.dwLine;
			if (info.bstrFunction && info.bstrAddressOffset)
				loc.functionName = std::wstring(info.bstrFunction) + std::wstring(info.bstrAddressOffset);
			else if (info.bstrFunction)
				loc.functionName = info.bstrFunction;
			if (info.bstrAddress)
				loc.address = info.bstrAddress;
			if (info.bstrModuleUrl)
				loc.moduleName = info.bstrModuleUrl;
			if (info.bstrModuleUrl) SysFreeString(info.bstrModuleUrl);
			if (info.bstrAddress) SysFreeString(info.bstrAddress);
			if (info.bstrAddressAbsolute) SysFreeString(info.bstrAddressAbsolute);
			if (info.bstrAddressOffset) SysFreeString(info.bstrAddressOffset);
			if (info.bstrFunction) SysFreeString(info.bstrFunction);
		}
		context->Release();
	}
	pBPResolution->Release();
	return loc;
}

/// shows loc as the breakpoint's location (under _bpGuard)
static void setBoundLocation(BreakpointInfo * bp, const BoundLocation & loc) {
	bp->address = loc.address;
	bp->functionName = loc.functionName;
	bp->moduleName = loc.moduleName;
	bp->boundLine = loc.line;
}

/// writes =breakpoint-modified for a breakpoint changed by an event (under _bpGuard)
static void writeBreakpointModified(BreakpointInfo * bp) {
	if (bp->inserting)
		return; // the insert command reports it
	WstringBuffer buf;
	buf.append(L"=breakpoint-modified,bkpt=");
	bp->printBreakpointInfo(buf);
	writeStdout(buf.wstr());
}

HRESULT Debugger::OnDebugBreakpointBound(IDebugEngine2 *pEngine,
	IDebugProcess2 *pProcess,
	IDebugProgram2 *pProgram,
	IDebugThread2 *pThread,
	IDebugBreakpointBoundEvent2 * pEvent)
{
	UNUSED_EVENT_PARAMS;
	DUMP_EVENT(OnDebugBreakpointBound);
	// the engine calls first, without _bpGuard
	IDebugPendingBreakpoint2 * pPendingBP = NULL;
	if (FAILED(pEvent->GetPendingBreakpoint(&pPendingBP))) {
		CRLog::error("Cannot get pending breakpoint in OnDebugBreakpointBound");
		return E_FAIL;
	}
	IEnumDebugBoundBreakpoints2 * pEnum = NULL;
	if (FAILED(pEvent->EnumBoundBreakpoints(&pEnum))) {
		CRLog::error("Failed to get enum of bound breakpoints");
		pPendingBP->Release();
		return E_FAIL;
	}
	// all of them: a breakpoint can be bound at several addresses
	std::vector<IDebugBoundBreakpoint2 *> boundBPs;
	IDebugBoundBreakpoint2 * boundBp = NULL;
	ULONG fetched = 0;
	while (pEnum->Next(1, &boundBp, &fetched) == S_OK && fetched == 1) {
		boundBPs.push_back(boundBp);
		boundBp = NULL;
	}
	pEnum->Release();
	// shown if the breakpoint wasn't bound before
	BoundLocation loc;
	if (!boundBPs.empty())
		loc = getBoundLocation(boundBPs[0]);

	// declared before the guards: the last reference may go here, and ~BreakpointInfo releases
	// engine objects, so not under _bpGuard
	BreakpointInfoRef bp;
	bool enabled;
	{
		TimeCheckedGuardedArea guard(_bpGuard, "breakpoints");
		bp = _breakpointList.findByPendingBreakpoint(pPendingBP);
		pPendingBP->Release();
		if (!bp.Get()) {
			// unknown breakpoint
			CRLog::error("Unknown breakpoint request in OnDebugBreakpointBound");
			for (size_t i = 0; i < boundBPs.size(); i++)
				boundBPs[i]->Release();
			return E_FAIL;
		}
		bool wasBound = bp->bound;
		for (size_t i = 0; i < boundBPs.size(); i++) {
			boundBPs[i]->AddRef(); // kept for the Enable call below
			bp->addBound(boundBPs[i]);
		}
		if (!bp->bound) {
			CRLog::error("No bound breakpoints in OnDebugBreakpointBound");
			return E_FAIL;
		}
		enabled = bp->enabled;
		if (!wasBound) {
			setBoundLocation(bp.Get(), loc);
			// bound later: a pending (-f) breakpoint when a module with its code was loaded
			writeBreakpointModified(bp.Get());
		}
		// else bound at more addresses: the first one is shown
	}
	// the engine created them in the pending breakpoint's state; -break-enable/-break-disable
	// changes that and copies the bound breakpoints in two steps, so ones bound in between would
	// keep the old state. Enable() does nothing if the state is the same. Again until the state
	// read after the calls is the one set: a command that changed it meanwhile may have set these
	// before our calls.
	for (;;) {
		for (size_t i = 0; i < boundBPs.size(); i++) {
			HRESULT hr = boundBPs[i]->Enable(enabled ? TRUE : FALSE);
			if (FAILED(hr) && hr != E_BP_DELETED)
				CRLog::error("Failed to enable/disable breakpoint");
		}
		TimeCheckedGuardedArea guard(_bpGuard, "breakpoints");
		if (bp->enabled == enabled)
			break;
		enabled = bp->enabled;
	}
	for (size_t i = 0; i < boundBPs.size(); i++)
		boundBPs[i]->Release();
	return S_OK;
}

HRESULT Debugger::OnDebugBreakpointError(IDebugEngine2 *pEngine,
	IDebugProcess2 *pProcess,
	IDebugProgram2 *pProgram,
	IDebugThread2 *pThread,
	IDebugBreakpointErrorEvent2 * pEvent) 
{
	UNUSED_EVENT_PARAMS;
	DUMP_EVENT(OnDebugBreakpointError);
	IDebugErrorBreakpoint2 * pErrorBp = NULL;
	if (_paused || !_started) // not while the program runs
		_cmdinput.enable(true);
	// the engine calls first, without _bpGuard
	if (FAILED(pEvent->GetErrorBreakpoint(&pErrorBp))) {
		CRLog::error("pEvent->GetErrorBreakpoint failed");
		return E_FAIL;
	}

	IDebugPendingBreakpoint2 * pPendingBP = NULL;
	if (FAILED(pErrorBp->GetPendingBreakpoint(&pPendingBP))) {
		CRLog::error("Cannot get pending breakpoint in OnDebugBreakpointError");
		pErrorBp->Release();
		return E_FAIL;
	}
	bool hasResolution = false;
	bool hasMessage = false;
	std::wstring msg;
	IDebugErrorBreakpointResolution2 * pResolution = NULL;
	if (SUCCEEDED(pErrorBp->GetBreakpointResolution(&pResolution))) {
		hasResolution = true;
		BP_ERROR_RESOLUTION_INFO info;
		memset(&info, 0, sizeof(info));
		if (SUCCEEDED(pResolution->GetResolutionInfo(BPERESI_TYPE | BPERESI_MESSAGE, &info))) {
			if (info.bstrMessage) {
				msg = info.bstrMessage;
				SysFreeString(info.bstrMessage);
			}
			hasMessage = true;
		}
		pResolution->Release();
	}
	pErrorBp->Release();

	// declared before the guard: the last reference may go here, and ~BreakpointInfo releases
	// engine objects, so not under _bpGuard
	BreakpointInfoRef bp;
	TimeCheckedGuardedArea guard(_bpGuard, "breakpoints");
	bp = _breakpointList.findByPendingBreakpoint(pPendingBP);
	pPendingBP->Release();
	if (!bp.Get()) {
		// unknown breakpoint
		CRLog::error("Unknown breakpoint request in OnDebugBreakpointError");
		return E_FAIL;
	}
	bp->error = true;
	if (!hasResolution)
		return E_FAIL;
	if (hasMessage) {
		bp->errorMessage = msg;
		CRLog::info("Breakpoint binding error: %s", toUtf8z(msg));
	}
	// while inserting, the insert command reports the error (or keeps a pending -f breakpoint).
	// Later errors come when a module the breakpoint was bound to is unloaded: it stays, and
	// binds again when a module with its code is loaded.
	// S_OK: the engine keeps a pending breakpoint only if the event succeeds.
	return S_OK;
}

HRESULT Debugger::OnDebugBreakpointUnbound(IDebugEngine2 *pEngine,
	IDebugProcess2 *pProcess,
	IDebugProgram2 *pProgram,
	IDebugThread2 *pThread,
	IDebugBreakpointUnboundEvent2 * pEvent) 
{
	UNUSED_EVENT_PARAMS;
	DUMP_EVENT(OnDebugBreakpointUnbound);
	IDebugBoundBreakpoint2 * pBoundBP = NULL;
	if (FAILED(pEvent->GetBreakpoint(&pBoundBP)) || !pBoundBP) {
		CRLog::error("Cannot get bound breakpoint in OnDebugBreakpointUnbound");
		return E_FAIL;
	}
	// declared before the guards: the last reference may go here, and ~BreakpointInfo releases
	// engine objects, so not under _bpGuard
	BreakpointInfoRef bp;
	IDebugBoundBreakpoint2 * pNewFirst = NULL;
	{
		TimeCheckedGuardedArea guard(_bpGuard, "breakpoints");
		bp = _breakpointList.findByBoundBreakpoint(pBoundBP);
		ptrdiff_t index = bp.Get() ? bp->removeBound(pBoundBP) : -1;
		pBoundBP->Release();
		if (index < 0)
			return S_OK; // a deleted breakpoint's
		// its module was unloaded: the engine disposed the bound breakpoint
		if (bp->getBoundBreakpoints().empty()) {
			// pending again: binds when a module with its code is loaded
			bp->setUnbound();
			writeBreakpointModified(bp.Get());
			return S_OK;
		}
		if (index != 0)
			return S_OK; // the shown address is still bound
		// the shown address is gone: show the next one, read without _bpGuard
		pNewFirst = bp->getBoundBreakpoints()[0];
		pNewFirst->AddRef();
	}
	BoundLocation loc = getBoundLocation(pNewFirst);
	{
		TimeCheckedGuardedArea guard(_bpGuard, "breakpoints");
		// unless the breakpoint was deleted or changed meanwhile (a change shows its own location)
		bool listed = false;
		for (size_t i = 0; i < _breakpointList.size(); i++) {
			if (_breakpointList[i].Get() == bp.Get())
				listed = true;
		}
		const std::vector<IDebugBoundBreakpoint2 *> & bound = bp->getBoundBreakpoints();
		if (listed && !bound.empty() && bound[0] == pNewFirst) {
			setBoundLocation(bp.Get(), loc);
			writeBreakpointModified(bp.Get());
		}
	}
	pNewFirst->Release();
	return S_OK;
}

HRESULT Debugger::OnDebugException(IDebugEngine2 *pEngine,
	IDebugProcess2 *pProcess,
	IDebugProgram2 *pProgram,
	IDebugThread2 *pThread,
	IDebugExceptionEvent2 * pEvent) 
{
	UNUSED_EVENT_PARAMS;
	if (pEvent->CanPassToDebuggee())
		pEvent->PassToDebuggee(TRUE);
	BSTR pdescription = NULL;
	pEvent->GetExceptionDescription(&pdescription);
	_exceptionDescription = fromBSTR(pdescription);
	writeDebuggerMessage(std::wstring(L"Exception: ") + _exceptionDescription);
	EXCEPTION_INFO info;
	memset(&info, 0, sizeof(info));
	std::wstring name;
	std::wstring programName;
	_exceptionCode = 0;
	_exceptionName.clear();
	if (!FAILED(pEvent->GetException(&info))) {
		_exceptionName = fromBSTR(info.bstrExceptionName);
		programName = fromBSTR(info.bstrProgramName);
		_exceptionCode = info.dwCode;
	}
	paused(pThread, PAUSED_BY_EXCEPTION);
	DUMP_EVENT(OnDebugException);
	return S_OK;
}

HRESULT Debugger::OnDebugMessage(IDebugEngine2 *pEngine,
	IDebugProcess2 *pProcess,
	IDebugProgram2 *pProgram,
	IDebugThread2 *pThread,
	IDebugMessageEvent2 * pEvent) 
{
	UNUSED_EVENT_PARAMS;
	DUMP_EVENT(OnDebugMessage);
	return S_OK;
}


// helper functions


// reads thread id from thread
DWORD getThreadId(IDebugThread2 * pThread) {
	if (!pThread)
		return 0;
	DWORD res = 0;
	if (FAILED(pThread->GetThreadId(&res)))
		return 0;
	return res;
}

// -data-disassemble, -data-read-memory-bytes, -data-write-memory-bytes

// the arguments of a -data command: options (those in withValue take the next argument as their value) and
// positional values, all unquoted; --thread, --frame and --thread-group are skipped (MICommand reads them), and
// everything after "--" is a value
struct DataCommandArgs {
	std::vector<std::pair<std::wstring, std::wstring> > options;
	wstring_vector values;
	bool has(const wchar_t * name) const {
		for (size_t i = 0; i < options.size(); i++)
			if (options[i].first == name)
				return true;
		return false;
	}
	std::wstring get(const wchar_t * name) const {
		for (size_t i = 0; i < options.size(); i++)
			if (options[i].first == name)
				return options[i].second;
		return std::wstring();
	}
};

static bool isOneOf(const std::wstring & s, const wchar_t * const * list) {
	for (size_t i = 0; list && list[i]; i++)
		if (s == list[i])
			return true;
	return false;
}

static DataCommandArgs parseDataCommandArgs(MICommand & cmd, const wchar_t * const * withValue) {
	static const wchar_t * const skipped[] = { L"--thread", L"--frame", L"--thread-group", NULL };
	DataCommandArgs res;
	bool onlyValues = false;
	for (size_t i = 0; i < cmd.params.size(); i++) {
		std::wstring p = cmd.params[i];
		if (onlyValues || p.length() < 2 || p[0] != '-' || iswdigit(p[1])) {
			res.values.push_back(unquoteMIString(p));
		} else if (p == L"--") {
			onlyValues = true;
		} else if (isOneOf(p, skipped)) {
			i++;
		} else if (isOneOf(p, withValue) && i + 1 < cmd.params.size()) {
			res.options.push_back(std::make_pair(p, unquoteMIString(cmd.params[i + 1])));
			i++;
		} else {
			res.options.push_back(std::make_pair(p, std::wstring()));
		}
	}
	return res;
}

// parses digits of a base (10 or 16) as a whole string; false for other characters and on overflow
static bool parseDigits(const std::wstring & s, unsigned base, uint64_t & value) {
	if (s.empty())
		return false;
	value = 0;
	for (size_t i = 0; i < s.length(); i++) {
		wchar_t ch = s[i];
		unsigned digit;
		if (ch >= '0' && ch <= '9')
			digit = ch - '0';
		else if (base == 16 && ch >= 'a' && ch <= 'f')
			digit = ch - 'a' + 10;
		else if (base == 16 && ch >= 'A' && ch <= 'F')
			digit = ch - 'A' + 10;
		else
			return false;
		if (value > (UINT64_MAX - digit) / base)
			return false;
		value = value * base + digit;
	}
	return true;
}

// parses a whole string as a number: 0x... hexadecimal, else decimal
static bool parseAddressNumber(const std::wstring & s, uint64_t & value) {
	if (s.length() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
		return parseDigits(s.substr(2), 16, value);
	return parseDigits(s, 10, value);
}

static std::wstring hexAddress(uint64_t addr) {
	wchar_t buf[32];
	swprintf_s(buf, L"0x%016llx", (unsigned long long)addr);
	return std::wstring(buf);
}

// the code context and instruction address of a frame (the caller releases the context)
static IDebugCodeContext2 * getFrameCode(IDebugStackFrame2 * frame, uint64_t & pc) {
	IDebugCodeContext2 * code = NULL;
	if (FAILED(frame->GetCodeContext(&code)) || !code)
		return NULL;
	CONTEXT_INFO info;
	memset(&info, 0, sizeof(info));
	std::wstring addr;
	if (SUCCEEDED(code->GetInfo(CIF_ADDRESS, &info)))
		addr = fromBSTR(info.bstrAddress);
	// hexadecimal, with or without 0x
	if (addr.length() > 2 && addr[0] == '0' && (addr[1] == 'x' || addr[1] == 'X'))
		addr = addr.substr(2);
	if (!parseDigits(addr, 16, pc)) {
		code->Release();
		return NULL;
	}
	return code;
}

// the address an MI address expression gives in a frame: a number (0x... or decimal), or a D expression such as
// &x, p or $pc + 16 ($pc is the frame's instruction address)
static bool evaluateAddress(IDebugStackFrame2 * frame, std::wstring expr, uint64_t pc, uint64_t & addr, std::wstring & error) {
	for (size_t pos = expr.find(L"$pc"); pos != std::wstring::npos; pos = expr.find(L"$pc", pos))
		expr.replace(pos, 3, hexAddress(pc));
	if (parseAddressNumber(expr, addr))
		return true;
	IDebugProperty2 * prop = evaluateInFrame(frame, expr, EVAL_NOSIDEEFFECTS | EVAL_NOFUNCEVAL, error);
	if (!prop)
		return false;
	DEBUG_PROPERTY_INFO info;
	memset(&info, 0, sizeof(info));
	HRESULT hr = prop->GetPropertyInfo(DEBUGPROP_INFO_VALUE | DEBUGPROP_INFO_ATTRIB, 16, EVAL_TIMEOUT_MS, NULL, 0, &info);
	prop->Release();
	std::wstring value = fromBSTR(info.bstrValue);
	if (FAILED(hr) || (info.dwAttrib & DBG_ATTRIB_VALUE_ERROR)) {
		error = value.empty() ? std::wstring(L"Cannot evaluate ") + expr : value;
		return false;
	}
	// a pointer or an integer, maybe followed by more text (a pointer's target)
	size_t len = 0;
	while (len < value.length() && value[len] != ' ')
		len++;
	if (!parseAddressNumber(value.substr(0, len), addr)) {
		error = std::wstring(L"Not an address: ") + expr + L" = " + value;
		return false;
	}
	return true;
}

// a memory context at addr, made from the frame's code context (the caller releases it)
static IDebugMemoryContext2 * memoryContextAt(IDebugCodeContext2 * code, uint64_t pc, uint64_t addr) {
	IDebugMemoryContext2 * res = NULL;
	HRESULT hr = addr >= pc ? code->Add(addr - pc, &res) : code->Subtract(pc - addr, &res);
	return SUCCEEDED(hr) ? res : NULL;
}

IDebugStackFrame2 * Debugger::getDataCommandFrame(MICommand & cmd) {
	if (!_paused || _stopped) {
		writeErrorMessage(cmd.requestId, std::wstring(L"Cannot access memory of a running or terminated process"));
		return NULL;
	}
	IDebugStackFrame2 * frame = getStackFrame(cmd.threadId, cmd.frameId);
	if (!frame)
		writeErrorMessage(cmd.requestId, std::wstring(L"cannot find specified thread or stack frame"));
	return frame;
}

static void freeDisassemblyData(DisassemblyData & d) {
	SysFreeString(d.bstrAddress);
	SysFreeString(d.bstrAddressOffset);
	SysFreeString(d.bstrCodeBytes);
	SysFreeString(d.bstrOpcode);
	SysFreeString(d.bstrOperands);
	SysFreeString(d.bstrSymbol);
	SysFreeString(d.bstrDocumentUrl);
	memset(&d, 0, sizeof(d));
}

// the function of an address and the offset from its start
static void getFunctionAndOffset(IDebugDisassemblyStream2 * stream, uint64_t addr, std::wstring & func, uint64_t & offset) {
	func.clear();
	offset = 0;
	IDebugCodeContext2 * code = NULL;
	if (FAILED(stream->GetCodeContext(addr, &code)) || !code)
		return;
	CONTEXT_INFO info;
	memset(&info, 0, sizeof(info));
	if (SUCCEEDED(code->GetInfo(CIF_FUNCTION | CIF_ADDRESSOFFSET, &info))) {
		func = fromBSTR(info.bstrFunction);
		std::wstring off = fromBSTR(info.bstrAddressOffset); // "+0x1f", or none at the start
		if (off.length() > 1 && off[0] == '+')
			parseAddressNumber(off.substr(1), offset);
	}
	code->Release();
}

// the source line of an address, from the document context of its code context (0 if it has none)
static uint64_t getSourceLine(IDebugDisassemblyStream2 * stream, uint64_t addr, std::wstring & file) {
	uint64_t line = 0;
	IDebugCodeContext2 * code = NULL;
	if (FAILED(stream->GetCodeContext(addr, &code)) || !code)
		return 0;
	IDebugDocumentContext2 * doc = NULL;
	if (SUCCEEDED(code->GetDocumentContext(&doc)) && doc) {
		TEXT_POSITION begin = { 0 }, end = { 0 };
		BSTR name = NULL;
		if (SUCCEEDED(doc->GetStatementRange(&begin, &end)) && SUCCEEDED(doc->GetName(GN_FILENAME, &name))) {
			file = fromBSTR(name);
			line = (uint64_t)end.dwLine + 1;
		}
		SysFreeString(name);
		doc->Release();
	}
	code->Release();
	return line;
}

// at most this many instructions per -data-disassemble
static const size_t MAX_DISASSEMBLY_INSTRUCTIONS = 10000;

// -data-disassemble [-s START -e END | -a ADDR] [--opcodes none|bytes|display] [--source] [--] [MODE]
// modes as in GDB: 0 instructions, 2 with opcodes, 4 (and the deprecated 1) with source lines, 5 (and 3) with both;
// source lines group the instructions in address order
void Debugger::handleDataDisassembleCommand(MICommand & cmd) {
	static const wchar_t * const withValue[] = { L"-s", L"-e", L"-a", L"-f", L"-l", L"-n", L"--opcodes", NULL };
	DataCommandArgs args = parseDataCommandArgs(cmd, withValue);
	if (args.values.size() > 1) {
		writeErrorMessage(cmd.requestId, std::wstring(L"-data-disassemble: Too many arguments (expressions with spaces must be quoted)"));
		return;
	}
	uint64_t mode = 0;
	if (!args.values.empty() && !parseDigits(args.values[0], 10, mode))
		mode = 6;
	if (mode > 5) {
		writeErrorMessage(cmd.requestId, std::wstring(L"-data-disassemble: Mode argument must be in the range 0-5."));
		return;
	}
	bool withSource = mode == 1 || mode == 3 || mode == 4 || mode == 5 || args.has(L"--source");
	std::wstring opcodesOption = args.get(L"--opcodes");
	bool withOpcodes = mode == 2 || mode == 3 || mode == 5 || opcodesOption == L"bytes" || opcodesOption == L"display";
	bool byFunction = args.has(L"-a");
	if (args.has(L"-f") || args.has(L"-l") || !(byFunction || (args.has(L"-s") && args.has(L"-e")))) {
		writeErrorMessage(cmd.requestId, std::wstring(L"-data-disassemble: Usage: [-s START -e END | -a ADDR] [--] [MODE] (-f/-l are not supported)"));
		return;
	}
	IDebugStackFrame2 * frame = getDataCommandFrame(cmd);
	if (!frame)
		return;
	uint64_t pc = 0;
	IDebugCodeContext2 * code = getFrameCode(frame, pc);
	std::wstring error;
	uint64_t start = 0, end = 0;
	bool ok = code != NULL;
	if (ok && byFunction)
		ok = evaluateAddress(frame, args.get(L"-a"), pc, start, error);
	else if (ok)
		ok = evaluateAddress(frame, args.get(L"-s"), pc, start, error) && evaluateAddress(frame, args.get(L"-e"), pc, end, error);
	frame->Release();
	IDebugMemoryContext2 * mem = ok ? memoryContextAt(code, pc, start) : NULL;
	IDebugCodeContext2 * startCode = NULL;
	if (mem) {
		mem->QueryInterface(IID_IDebugCodeContext2, (void**)&startCode);
		mem->Release();
	}
	if (code)
		code->Release();
	IDebugDisassemblyStream2 * stream = NULL;
	if (!startCode || FAILED(_pProgram->GetDisassemblyStream(DSS_ALL, startCode, &stream)) || !stream) {
		if (startCode)
			startCode->Release();
		writeErrorMessage(cmd.requestId, error.empty() ? std::wstring(L"Cannot disassemble at this address") : error);
		return;
	}
	std::wstring function;
	uint64_t functionStart = 0;
	if (byFunction) {
		// the whole function: from its start while the instructions are in it
		uint64_t offset = 0;
		getFunctionAndOffset(stream, start, function, offset);
		if (function.empty()) {
			startCode->Release();
			stream->Release();
			writeErrorMessage(cmd.requestId, std::wstring(L"No function contains the specified address"));
			return;
		}
		start -= offset;
		functionStart = start;
		startCode->Release();
		startCode = NULL;
		if (FAILED(stream->GetCodeContext(start, &startCode)) || !startCode) {
			stream->Release();
			writeErrorMessage(cmd.requestId, std::wstring(L"Cannot disassemble at this address"));
			return;
		}
	}
	HRESULT hr = stream->Seek(SEEK_START_CODECONTEXT, startCode, 0, 0);
	startCode->Release();
	WstringBuffer buf;
	buf.appendUlongIfNonEmpty(cmd.requestId);
	buf.append(L"^done,asm_insns=[");
	DISASSEMBLY_STREAM_FIELDS fields = DSF_CODELOCATIONID | DSF_OPCODE | DSF_POSITION | DSF_DOCUMENTURL | DSF_FLAGS | (withOpcodes ? DSF_CODEBYTES : 0);
	const DWORD CHUNK = 64;
	DisassemblyData data[CHUNK];
	memset(data, 0, sizeof(data));
	size_t count = 0;
	bool done = FAILED(hr);
	bool groupOpen = false;
	bool firstInGroup = true;
	bool tooLong = false;
	uint64_t groupLine = 0;
	std::wstring file;
	while (!done && count < MAX_DISASSEMBLY_INSTRUCTIONS) {
		DWORD read = 0;
		// the stream decodes the blocks around its anchor: anchor it where the last read ended
		if (count > 0 && FAILED(stream->Seek(SEEK_START_CURRENT, NULL, 0, 0)))
			break;
		if (FAILED(stream->Read(CHUNK, fields, &read, data)) || read == 0)
			break;
		for (DWORD i = 0; i < read; i++) {
			uint64_t addr = data[i].uCodeLocationId;
			std::wstring func;
			uint64_t offset = 0;
			if (!done)
				getFunctionAndOffset(stream, addr, func, offset);
			// the end of the range; the end of the function: another start, or another name (the padding after it
			// has the name of a public symbol)
			if (!done && ((!byFunction && addr >= end) || (byFunction && (func != function || addr - offset != functionStart))))
				done = true;
			if (!done && count >= MAX_DISASSEMBLY_INSTRUCTIONS) {
				tooLong = true;
				done = true;
			}
			if (done) {
				freeDisassemblyData(data[i]);
				continue;
			}
			if (data[i].dwFields & DSF_DOCUMENTURL)
				file = fromBSTR(data[i].bstrDocumentUrl);
			bool hasSource = (data[i].dwFields & DSF_FLAGS) && (data[i].dwFlags & DF_HASSOURCE);
			// a new group: a new source line (the stream gives the position at the first instruction of a line), the
			// first instruction (maybe in the middle of a line), instructions without source after a line
			if (withSource && ((data[i].dwFields & DSF_POSITION) || !groupOpen || (!hasSource && groupLine != 0))) {
				if (groupOpen)
					buf.append(L"]},");
				buf.append(L"src_and_asm_line={");
				uint64_t line = 0;
				if (data[i].dwFields & DSF_POSITION)
					line = data[i].posEnd.dwLine + 1;
				else if (hasSource)
					line = getSourceLine(stream, addr, file);
				groupLine = line;
				buf.appendStringParam(L"line", toWstring(line));
				buf.appendStringParam(L"file", line ? file : std::wstring());
				buf.appendStringParam(L"fullname", line ? file : std::wstring());
				buf.append(L",line_asm_insn=[");
				groupOpen = true;
				firstInGroup = true;
			}
			if (withSource ? !firstInGroup : count > 0)
				buf.append(L",");
			firstInGroup = false;
			buf.append(L"{");
			buf.appendStringParam(L"address", hexAddress(addr));
			buf.appendStringParamIfNonEmpty(L"func-name", func);
			if (!func.empty())
				buf.appendStringParam(L"offset", toWstring(offset));
			if (withOpcodes) {
				std::wstring bytes = fromBSTR(data[i].bstrCodeBytes);
				for (size_t k = 0; k < bytes.length(); k++)
					bytes[k] = towlower(bytes[k]);
				buf.appendStringParam(L"opcodes", bytes);
			}
			buf.appendStringParam(L"inst", fromBSTR(data[i].bstrOpcode));
			buf.append(L"}");
			count++;
			freeDisassemblyData(data[i]);
		}
	}
	stream->Release();
	if (tooLong) {
		writeErrorMessage(cmd.requestId, std::wstring(L"-data-disassemble: More than ") + toWstring(MAX_DISASSEMBLY_INSTRUCTIONS) + L" instructions: ask for a smaller range");
		return;
	}
	if (groupOpen)
		buf.append(L"]}");
	buf.append(L"]");
	writeStdout(buf.wstr());
}

// -data-read-memory-bytes [-o OFFSET] ADDRESS COUNT: the readable blocks of the range
void Debugger::handleDataReadMemoryBytesCommand(MICommand & cmd) {
	static const wchar_t * const withValue[] = { L"-o", NULL };
	DataCommandArgs args = parseDataCommandArgs(cmd, withValue);
	uint64_t count = 0;
	int64_t offset = 0;
	if (args.values.size() != 2 || !parseAddressNumber(args.values[1], count) || count == 0 || count > 0x1000000) {
		writeErrorMessage(cmd.requestId, std::wstring(L"Usage: -data-read-memory-bytes [-o OFFSET] ADDRESS COUNT (COUNT up to 16 MB)"));
		return;
	}
	if (args.has(L"-o"))
		offset = _wtoi64(args.get(L"-o").c_str());
	IDebugStackFrame2 * frame = getDataCommandFrame(cmd);
	if (!frame)
		return;
	uint64_t pc = 0, addr = 0;
	std::wstring error;
	IDebugCodeContext2 * code = getFrameCode(frame, pc);
	bool ok = code && evaluateAddress(frame, args.values[0], pc, addr, error);
	frame->Release();
	IDebugMemoryBytes2 * bytes = NULL;
	if (ok && (FAILED(_pProgram->GetMemoryBytes(&bytes)) || !bytes))
		ok = false;
	if (!ok) {
		if (code)
			code->Release();
		writeErrorMessage(cmd.requestId, error.empty() ? std::wstring(L"Cannot access memory") : error);
		return;
	}
	addr += (uint64_t)offset;
	std::vector<BYTE> mem((size_t)count);
	WstringBuffer buf;
	buf.appendUlongIfNonEmpty(cmd.requestId);
	buf.append(L"^done,memory=[");
	bool any = false;
	// a read returns the readable bytes at its start and the unreadable ones after them
	uint64_t pos = 0;
	while (pos < count) {
		IDebugMemoryContext2 * mc = memoryContextAt(code, pc, addr + pos);
		DWORD read = 0, unreadable = 0;
		HRESULT hr = mc ? bytes->ReadAt(mc, (DWORD)(count - pos), &mem[(size_t)pos], &read, &unreadable) : E_FAIL;
		if (mc)
			mc->Release();
		if (FAILED(hr) || (read == 0 && unreadable == 0))
			break;
		if (read > 0) {
			static const wchar_t digits[] = L"0123456789abcdef";
			std::wstring contents;
			contents.reserve(read * 2);
			for (DWORD i = 0; i < read; i++) {
				contents += digits[mem[(size_t)pos + i] >> 4];
				contents += digits[mem[(size_t)pos + i] & 15];
			}
			if (any)
				buf.append(L",");
			buf.append(L"{");
			buf.appendStringParam(L"begin", hexAddress(addr + pos));
			buf.appendStringParam(L"offset", hexAddress(pos));
			buf.appendStringParam(L"end", hexAddress(addr + pos + read));
			buf.appendStringParam(L"contents", contents);
			buf.append(L"}");
			any = true;
		}
		pos += read + unreadable;
	}
	bytes->Release();
	code->Release();
	if (!any) {
		writeErrorMessage(cmd.requestId, std::wstring(L"Unable to read memory."));
		return;
	}
	buf.append(L"]");
	writeStdout(buf.wstr());
}

// -data-write-memory-bytes ADDRESS CONTENTS [COUNT]: CONTENTS are hex bytes, repeated to fill COUNT bytes
void Debugger::handleDataWriteMemoryBytesCommand(MICommand & cmd) {
	static const wchar_t * const withValue[] = { NULL };
	DataCommandArgs args = parseDataCommandArgs(cmd, withValue);
	std::vector<BYTE> data;
	bool valid = args.values.size() == 2 || args.values.size() == 3;
	std::wstring hex = valid ? args.values[1] : std::wstring();
	if (hex.empty() || hex.length() % 2 != 0)
		valid = false;
	for (size_t i = 0; valid && i < hex.length(); i += 2) {
		uint64_t b = 0;
		if (!iswxdigit(hex[i]) || !iswxdigit(hex[i + 1]) || !parseAddressNumber(L"0x" + hex.substr(i, 2), b))
			valid = false;
		data.push_back((BYTE)b);
	}
	uint64_t count = data.size();
	if (valid && args.values.size() == 3 && (!parseAddressNumber(args.values[2], count) || count > 0x1000000))
		valid = false;
	if (!valid) {
		writeErrorMessage(cmd.requestId, std::wstring(L"Usage: -data-write-memory-bytes ADDRESS HEX-CONTENTS [COUNT]"));
		return;
	}
	// COUNT bytes: the contents repeated, the last copy cut
	std::vector<BYTE> mem((size_t)count);
	for (size_t i = 0; i < mem.size(); i++)
		mem[i] = data[i % data.size()];
	IDebugStackFrame2 * frame = getDataCommandFrame(cmd);
	if (!frame)
		return;
	uint64_t pc = 0, addr = 0;
	std::wstring error;
	IDebugCodeContext2 * code = getFrameCode(frame, pc);
	bool ok = code && evaluateAddress(frame, args.values[0], pc, addr, error);
	frame->Release();
	IDebugMemoryBytes2 * bytes = NULL;
	IDebugMemoryContext2 * mc = ok ? memoryContextAt(code, pc, addr) : NULL;
	if (mc && (FAILED(_pProgram->GetMemoryBytes(&bytes)) || !bytes))
		ok = false;
	ok = ok && mc && (mem.empty() || SUCCEEDED(bytes->WriteAt(mc, (DWORD)mem.size(), &mem[0])));
	if (bytes)
		bytes->Release();
	if (mc)
		mc->Release();
	if (code)
		code->Release();
	if (!ok) {
		writeErrorMessage(cmd.requestId, error.empty() ? std::wstring(L"Cannot access memory at address ") + args.values[0] : error);
		return;
	}
	writeResultMessage(cmd.requestId, L"done");
}

// -data-list-register-names, -data-list-register-values

// a register of a frame: its name (GDB's where GDB has one) and its value as mago formats it for Visual Studio's
// Registers window: hexadecimal digits for integers and vectors, a signed decimal for floats; frames above the
// caller of the top one have only the instruction, stack and frame pointers (the others are zeros, unavailable)
struct FrameRegister {
	std::wstring name;
	std::wstring value;
	bool unavailable;
};

static bool isHexDigits(const std::wstring & s) {
	if (s.empty())
		return false;
	for (size_t i = 0; i < s.length(); i++)
		if (!iswxdigit(s[i]))
			return false;
	return true;
}

// GDB's name of a register mago names for Visual Studio: lower case, and GDB's names of the flags and x87 registers
static std::wstring gdbRegisterName(std::wstring name) {
	static const wchar_t * const names[][2] = {
		{ L"efl", L"eflags" }, { L"ctrl", L"fctrl" }, { L"stat", L"fstat" }, { L"tag", L"ftag" },
		{ L"fpeip", L"fioff" }, { L"fpedo", L"fooff" }, { NULL, NULL }
	};
	for (size_t i = 0; i < name.length(); i++)
		name[i] = towlower(name[i]);
	for (size_t i = 0; names[i][0]; i++)
		if (name == names[i][0])
			return names[i][1];
	return name;
}

// the registers of a frame, in mago's order (CPU, segments, x87, MMX, SSE, SSE2), without mago's views of parts of
// other registers: the flag bits of EFL, and the XMM registers as floats, doubles and integers (on x64 XMM10 is both
// a float of xmm1 and the register xmm10: only whole XMM registers have 128-bit values); the numbers are the
// indexes, the same for every frame of a program (a value is formatted by the register's type, from the
// architecture's register table, also when the register is unavailable)
static bool getFrameRegisters(IDebugStackFrame2 * frame, std::vector<FrameRegister> & regs) {
	static const wchar_t * const flagBits[] = { L"OF", L"DF", L"IF", L"SF", L"ZF", L"AF", L"PF", L"CF", NULL };
	ULONG groupCount = 0;
	IEnumDebugPropertyInfo2 * groups = NULL;
	if (FAILED(frame->EnumProperties(DEBUGPROP_INFO_PROP, 16, guidFilterRegisters, EVAL_TIMEOUT_MS, &groupCount, &groups)) || !groups)
		return false;
	for (ULONG g = 0; g < groupCount; g++) {
		DEBUG_PROPERTY_INFO groupInfo;
		memset(&groupInfo, 0, sizeof(groupInfo));
		ULONG fetched = 0;
		if (FAILED(groups->Next(1, &groupInfo, &fetched)) || fetched != 1)
			break;
		IEnumDebugPropertyInfo2 * items = NULL;
		if (groupInfo.pProperty && SUCCEEDED(groupInfo.pProperty->EnumChildren(DEBUGPROP_INFO_NAME | DEBUGPROP_INFO_VALUE | DEBUGPROP_INFO_ATTRIB, 16,
				guidFilterRegisters, DBG_ATTRIB_ALL, NULL, EVAL_TIMEOUT_MS, &items)) && items) {
			for (;;) {
				DEBUG_PROPERTY_INFO info;
				memset(&info, 0, sizeof(info));
				fetched = 0;
				if (FAILED(items->Next(1, &info, &fetched)) || fetched != 1)
					break;
				FrameRegister reg;
				reg.name = fromBSTR(info.bstrName);
				reg.value = fromBSTR(info.bstrValue);
				reg.unavailable = (info.dwFields & DEBUGPROP_INFO_ATTRIB) && (info.dwAttrib & DBG_ATTRIB_VALUE_NAT);
				if (info.pProperty)
					info.pProperty->Release();
				bool view = isOneOf(reg.name, flagBits)
					|| (reg.name.compare(0, 3, L"XMM") == 0 && !(reg.value.length() == 32 && isHexDigits(reg.value)));
				if (!view && !reg.name.empty()) {
					reg.name = gdbRegisterName(reg.name);
					regs.push_back(reg);
				}
			}
			items->Release();
		}
		SysFreeString(groupInfo.bstrName);
		SysFreeString(groupInfo.bstrFullName);
		if (groupInfo.pProperty)
			groupInfo.pProperty->Release();
	}
	groups->Release();
	return !regs.empty();
}

// a register value in an MI format: integers (up to 16 hexadecimal digits, as wide as the register) in x
// (hexadecimal), z (hexadecimal with leading zeros), o (octal), t (binary), d and N (signed decimal) or r (as x);
// vectors (32 digits, the bytes in memory order) in hexadecimal as 128-bit numbers in any format; floats as mago's
// decimal in any format
static std::wstring formatRegisterValue(const std::wstring & value, wchar_t fmt) {
	if (!isHexDigits(value))
		return value;
	std::wstring digits;
	if (value.length() == 32) {
		for (size_t i = 32; i >= 2; i -= 2)
			digits += value.substr(i - 2, 2);
	} else if (value.length() <= 16) {
		digits = value;
	} else {
		return value;
	}
	for (size_t i = 0; i < digits.length(); i++)
		digits[i] = towlower(digits[i]);
	if (fmt == 'z')
		return L"0x" + digits;
	size_t start = digits.find_first_not_of(L'0');
	std::wstring hex = start == std::wstring::npos ? std::wstring(L"0") : digits.substr(start);
	if (value.length() == 32 || fmt == 'x' || fmt == 'r')
		return L"0x" + hex;
	uint64_t n = 0;
	parseDigits(digits, 16, n);
	wchar_t buf[80];
	if (fmt == 'o') {
		swprintf_s(buf, n ? L"0%llo" : L"%llo", (unsigned long long)n);
	} else if (fmt == 't') {
		size_t len = 0;
		do {
			buf[len++] = (n & 1) ? '1' : '0';
			n >>= 1;
		} while (n);
		buf[len] = 0;
		std::reverse(buf, buf + len);
	} else {
		// d, N: signed in the register's width
		unsigned bits = (unsigned)digits.length() * 4;
		int64_t v = bits < 64 && (n >> (bits - 1)) ? (int64_t)(n - (1ULL << bits)) : (int64_t)n;
		swprintf_s(buf, L"%lld", (long long)v);
	}
	return buf;
}

// -data-list-register-names [REGNO...]
// -data-list-register-values [--skip-unavailable] FMT [REGNO...]
// the registers of the frame given by --thread and --frame (the current one if not given), all or the given ones;
// unavailable values are <unavailable>, or left out with --skip-unavailable
void Debugger::handleDataListRegistersCommand(MICommand & cmd, bool values) {
	static const wchar_t * const withValue[] = { NULL };
	static const wchar_t * const formats = L"xztodNr";
	DataCommandArgs args = parseDataCommandArgs(cmd, withValue);
	size_t first = values ? 1 : 0;
	if (values && (args.values.size() < 1 || args.values[0].length() != 1 || !wcschr(formats, args.values[0][0]))) {
		writeErrorMessage(cmd.requestId, std::wstring(L"-data-list-register-values: Usage: -data-list-register-values [--skip-unavailable] <format> [<regnum1>...<regnumN>] (format: x, z, t, o, d, N or r)"));
		return;
	}
	if (!_paused || _stopped) {
		writeErrorMessage(cmd.requestId, std::wstring(L"No registers."));
		return;
	}
	IDebugStackFrame2 * frame = getStackFrame(cmd.threadId, cmd.frameId);
	if (!frame) {
		writeErrorMessage(cmd.requestId, std::wstring(L"cannot find specified thread or stack frame"));
		return;
	}
	std::vector<FrameRegister> regs;
	bool ok = getFrameRegisters(frame, regs);
	frame->Release();
	if (!ok) {
		writeErrorMessage(cmd.requestId, std::wstring(L"No registers."));
		return;
	}
	std::vector<size_t> numbers;
	for (size_t i = first; i < args.values.size(); i++) {
		uint64_t n = 0;
		if (!parseDigits(args.values[i], 10, n) || n >= regs.size()) {
			writeErrorMessage(cmd.requestId, std::wstring(L"bad register number"));
			return;
		}
		numbers.push_back((size_t)n);
	}
	if (args.values.size() == first)
		for (size_t i = 0; i < regs.size(); i++)
			numbers.push_back(i);
	WstringBuffer buf;
	buf.appendUlongIfNonEmpty(cmd.requestId);
	buf.append(values ? L"^done,register-values=[" : L"^done,register-names=[");
	bool any = false;
	for (size_t i = 0; i < numbers.size(); i++) {
		const FrameRegister & reg = regs[numbers[i]];
		if (values && reg.unavailable && cmd.skipUnavailable)
			continue;
		if (any)
			buf.append(L",");
		any = true;
		if (values) {
			buf.append(L"{");
			buf.appendStringParam(L"number", std::to_wstring(numbers[i]));
			buf.appendStringParam(L"value", reg.unavailable ? std::wstring(L"<unavailable>") : formatRegisterValue(reg.value, args.values[0][0]));
			buf.append(L"}");
		} else {
			buf.appendStringLiteral(reg.name);
		}
	}
	buf.append(L"]");
	writeStdout(buf.wstr());
}
