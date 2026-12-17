#pragma once

#include <string>
#include <array>
#include <vector>
#include <atomic>
#include <stdint.h>
#include "logger.h"
#include "../../Include/SmartPtr.h"

typedef unsigned __int64 ulong;
// magic constant for non-specified MI request id
const uint64_t UNSPECIFIED_REQUEST_ID = 0xFFFFFFFFFFFFFFFEull;

typedef std::vector<std::wstring> wstring_vector;
typedef std::pair<std::wstring, std::wstring> wstring_pair;
typedef std::vector<wstring_pair> param_vector;

#include "micommand.h"

#define DEFAULT_GUARD_TIMEOUT 50
#ifdef _DEBUG
#define DEBUG_LOCK_WAIT 1
#endif

class Mutex {
	HANDLE _mutex;
public:
	Mutex()
	{
		_mutex = CreateMutex(NULL, FALSE, NULL);
	}

	~Mutex()
	{
		CloseHandle(_mutex);
	}

	void Lock()
	{
		WaitForSingleObject(
			_mutex,    // handle to mutex
			INFINITE);  // no time-out interval
	}

	void Unlock()
	{
		ReleaseMutex(_mutex);
	}
};

class TimeCheckedGuardedArea
{
	Mutex&  mGuard;
#ifdef DEBUG_LOCK_WAIT
	const char * lockName;
	uint64_t warnTimeout;
	uint64_t startWaitLock;
	uint64_t endWaitLock;
	uint64_t endLock;
#endif
public:
	explicit TimeCheckedGuardedArea(Mutex& guard, const char * name, uint64_t timeout = DEFAULT_GUARD_TIMEOUT)
		: mGuard(guard)
#ifdef DEBUG_LOCK_WAIT
		, lockName(name), warnTimeout(timeout), startWaitLock(0), endWaitLock(0), endLock(0)
#endif
	{
		UNREFERENCED_PARAMETER(timeout);
		UNREFERENCED_PARAMETER(name);
#ifdef DEBUG_LOCK_WAIT
		startWaitLock = GetCurrentTimeMillis();
#endif
		mGuard.Lock();
#ifdef DEBUG_LOCK_WAIT
		endWaitLock = GetCurrentTimeMillis();
		if (endWaitLock - startWaitLock > warnTimeout)
			CRLog::warn("Lock wait timeout exceeded for guard %s: %llu ms", lockName, endWaitLock - startWaitLock);
#endif
	}

	~TimeCheckedGuardedArea()
	{
		mGuard.Unlock();
#ifdef DEBUG_LOCK_WAIT
		endLock = GetCurrentTimeMillis();
		if (endLock - endWaitLock > warnTimeout)
			CRLog::warn("Lock hold timeout exceeded for guard %s: %llu ms", lockName, endLock - endWaitLock);
#endif
	}

private:
	TimeCheckedGuardedArea& operator =(TimeCheckedGuardedArea& other) {
		UNREFERENCED_PARAMETER(other);
		return *this;
	}
};




template <typename T>
struct Buffer {
private:
	T * _buf;
	int _size;
	int _len;
public:
	Buffer() : _buf(NULL), _size(0), _len(0) {}
	~Buffer() {
		clear();
	}
	int length() const { return _len; }
	int size() const { return _size; }
	void reset() {
		_len = 0;
		if (_buf)
			_buf[_len] = 0;
	}
	void clear() {
		_len = 0;
		_size = 0;
		if (_buf) {
			free(_buf);
			_buf = NULL;
		}
	}
	T * ptr() { return _buf; }
	void reserve(int sz) {
		// ensure there is sz free items in buffer
		int newSize = _len + sz + 1;
		if (newSize > _size) {
			if (newSize < 64) {
				newSize = 64;
			} else {
				if (newSize < _size * 2)
					newSize = _size * 2;
			}
			_buf = (T*)realloc(_buf, newSize * sizeof(T));
			for (int i = _size; i < newSize; i++)
				_buf[i] = 0; // fill with zeroes
			_size = newSize;
		}
	}
	/// if length is greater than requested, remove extra items from end of buffer
	void truncate(int newLength) {
		if (newLength >= 0 && _len > newLength) {
			_len = newLength;
			if (_buf)
				_buf[_len] = 0;
		}
	}
	void append(T item) {
		reserve(1);
		_buf[_len++] = item;
		_buf[_len] = 0; // trailing zero, just in case
	}
	Buffer & operator += (T item) {
		append(item);
		return *this;
	}
	Buffer & operator += (const Buffer & items) {
		append(items.c_str(), items.length());
		return *this;
	}
	/// append z-string
	Buffer & operator += (const T * items) {
		append(items);
		return *this;
	}
	/// append several items
	void append(const T * items, size_t count) {
		if (count <= 0 || !items)
			return;
		reserve(count);
		for (unsigned i = 0; i < count; i++) {
			_buf[_len + i] = items[i];
		}
		_len += count;
		_buf[_len] = 0; // trailing zero, just in case
	}
	void append(const T * s) {
		int len = 0;
		for (; s[len]; len++)
			;
		append(s, len);
	}
	/// replace item
	void replace(T replaceWhat, T replaceWith) {
		for (int i = 0; i < _len; i++)
			if (_buf[i] == replaceWhat)
				_buf[i] = replaceWith;
	}
	void assign(const T * s, size_t count) {
		reset();
		append(s, count);
	}
	void assign(const T * s) {
		reset();
		append(s);
	}
	/// return item by index, or 0 if index out of bounds
	T operator[] (int index) { return (index >= 0 && index < _len) ? _buf[index] : 0; }
	const T * c_str() const {
		return _buf;
	}
	bool empty() const { return _length == 0; }
	bool isNull() const { return !_buf; }
	/// returns last item
	T last() const { return (_len > 0) ? _buf[_len - 1] : 0; }
	/// return true if last item equals to specified one
	bool endsWith(T item) const {
		return (last() == item);
	}
	void trimEol() {
		while (last() == '\n' || last() == '\r')
			truncate(_len - 1);
	}
	void appendIfLastItemNotEqual(T itemToAppend, T lastItemNotEqual) {
		if (last() != lastItemNotEqual)
			append(itemToAppend);
	}
	void appendIfLastItemNotEqual(const T * zitemsToAppend, T lastItemNotEqual) {
		if (last() != lastItemNotEqual)
			append(zitemsToAppend);
	}
};

std::string toUtf8(const std::wstring s);
std::wstring toUtf16(const std::string s);
#define toUtf8z(x) toUtf8(x).c_str()
#define toUtf16z(x) toUtf16(x).c_str()

struct StringBuffer : public Buffer<char> {
	StringBuffer & operator = (const std::string & s) { assign(s.c_str(), s.length()); return *this; }
	StringBuffer & operator += (char ch) { append(ch); return *this; }
	std::string str() { return std::string(c_str(), length()); }
	std::wstring wstr() { return toUtf16(str()); }
};


struct WstringBuffer : public Buffer<wchar_t> {
	WstringBuffer & pad(wchar_t ch, int len);
	WstringBuffer & operator = (const std::wstring & s) { assign(s.c_str(), s.length()); return *this; }
	WstringBuffer & operator += (const std::wstring & s) { append(s.c_str(), s.length()); return *this; }
	WstringBuffer & operator += (wchar_t ch) { append(ch); return *this; }
	WstringBuffer & appendUtf8(const char * s);
	std::string str() { return toUtf8(wstr()); }
	std::wstring wstr() { return std::wstring(c_str(), length()); }
	// appends double quoted string, e.g. "Some message.\n"
	WstringBuffer & appendStringLiteral(std::wstring s);
	// appends number
	WstringBuffer & appendUlongLiteral(uint64_t n);
	// appends number if non zero
	WstringBuffer & appendUlongIfNonEmpty(uint64_t n) { if (n != UNSPECIFIED_REQUEST_ID) appendUlongLiteral(n); return *this; }
	WstringBuffer & appendUlongParam(const wchar_t * paramName, uint64_t value, wchar_t appendCommaIfNotThisChar = '{') {
		if (last() != appendCommaIfNotThisChar)
			append(',');
		append(paramName);
		append('=');
		appendUlongLiteral(value);
		return *this;
	}
	WstringBuffer & appendUlongParamAsString(const wchar_t * paramName, uint64_t value, wchar_t appendCommaIfNotThisChar = '{') {
		if (last() != appendCommaIfNotThisChar)
			append(',');
		append(paramName);
		append('=');
		appendStringLiteral(std::to_wstring(value));
		return *this;
	}
	WstringBuffer & appendStringParam(const wchar_t * paramName, std::wstring value, wchar_t appendCommaIfNotThisChar = '{') {
		if (last() != appendCommaIfNotThisChar)
			append(',');
		append(paramName);
		append('=');
		appendStringLiteral(value);
		return *this;
	}
	WstringBuffer & appendStringParamIfNonEmpty(const wchar_t * paramName, std::wstring value, wchar_t appendCommaIfNotThisChar = '{') {
		if (!value.empty())
			appendStringParam(paramName, value, appendCommaIfNotThisChar);
		return *this;
	}
	/// append command line parameter, quote if if needed
	WstringBuffer & appendCommandLineParameter(std::wstring s);
};


// various parsing utility functions

/// trying to parse beginning of string as unsigned long; if found sequence of digits, trims beginning digits from s, puts parsed number into n, and returns true.
bool parseUlong(std::wstring & s, uint64_t &value);
/// parse whole string as ulong, return false if failed
bool toUlong(std::wstring s, uint64_t &value);
/// convert number to string
std::wstring toWstring(uint64_t n);
/// parse beginning of string as identifier, allowed chars: a..z, A..Z, _, - (if successful, removes ident from s and puts it to value, and returns true)
bool parseIdentifier(std::wstring & s, std::wstring & value);
// trim spaces and tabs from beginning of string
void skipWhiteSpace(std::wstring &s);
// split space separated parameters (properly handling spaces inside "double quotes")
void splitSpaceSeparatedParams(std::wstring s, wstring_vector & items);
// returns true if string is like -v -pvalue
bool isShortParamName(std::wstring & s);
// returns true if string is like --param --param=value
bool isLongParamName(std::wstring & s);
// returns true if string is like -v -pvalue --param --param=value
bool isParamName(std::wstring & s);
// split line into two parts (before,after) by specified character, returns true if character is found, otherwise s will be placed into before
bool splitByChar(std::wstring & s, wchar_t ch, std::wstring & before, std::wstring & after);
// split line into two parts (before,after) by specified character (search from end of string), returns true if character is found, otherwise s will be placed into before
bool splitByCharRev(std::wstring & s, wchar_t ch, std::wstring & before, std::wstring & after);

/// returns true if value ends with ending
inline bool endsWith(std::wstring const & value, std::wstring const & ending)
{
	if (ending.size() > value.size()) 
		return false;
	return std::equal(ending.rbegin(), ending.rend(), value.rbegin());
}


class RefCountedBase {
private:
	// atomic: references to breakpoints are taken and dropped by commands and by events, which
	// come on the engine's thread
	std::atomic<int> refCount;
public:
	RefCountedBase() : refCount(0) {}
	// a copy is a new object: no references yet
	RefCountedBase(const RefCountedBase &) : refCount(0) {}
	RefCountedBase & operator = (const RefCountedBase &) { return *this; }
	virtual ~RefCountedBase() {}
	void AddRef() {
		refCount++;
	}
	void Release() {
		if (--refCount <= 0)
			delete this;
	}
};

struct IDebugBoundBreakpoint2;
struct IDebugPendingBreakpoint2;
class BreakpointInfo : public RefCountedBase {
private:
	IDebugPendingBreakpoint2 * _pendingBreakpoint;
	/// one per address the breakpoint is bound to (a template instantiated more than once, the same
	/// code in the executable and a DLL), each with its own reference
	std::vector<IDebugBoundBreakpoint2 *> _boundBreakpoints;
public:
	uint64_t id;
	uint64_t requestId;
	std::wstring insertCommandText;
	std::wstring address;
	std::wstring functionName;
	std::wstring fileName;
	std::wstring labelName;
	std::wstring moduleName;
	std::wstring originalLocation;
	int line;
	int boundLine;
	int times;
	bool enabled;
	bool pending;
	bool temporary;
	bool bound;
	bool error;
	/// true while -break-insert binds it: the engine sends the bound or error event from Bind(),
	/// and the insert command reports the result
	bool inserting;
	std::wstring errorMessage;
	BreakpointInfo();
	virtual ~BreakpointInfo();

	uint64_t assignId();

	BreakpointInfo & operator = (const BreakpointInfo & v);
	bool fromCommand(MICommand & cmd);
	bool validateParameters();
	// debug dump
	std::wstring dumpParams();
	/// print mi2 breakpoint info
	void printBreakpointInfo(WstringBuffer & buf);
	/// request binding, return true if request is sent ok
	bool bind();

	void setPending(IDebugPendingBreakpoint2 * pPendingBp);
	/// adds a bound breakpoint and takes over the caller's reference to it
	void addBound(IDebugBoundBreakpoint2 * pBoundBp);
	/// removes a bound breakpoint (its module was unloaded); returns its index, or -1
	ptrdiff_t removeBound(IDebugBoundBreakpoint2 * pBoundBp);
	/// no bound breakpoint left: pending again, until a module with its code is loaded
	void setUnbound();
	void setBindError();
	IDebugPendingBreakpoint2 * getPendingBreakpoint() { return _pendingBreakpoint; }
	const std::vector<IDebugBoundBreakpoint2 *> & getBoundBreakpoints() { return _boundBreakpoints; }
	bool hasBoundBreakpoint(IDebugBoundBreakpoint2 * pBoundBp);

};

typedef RefPtr<BreakpointInfo> BreakpointInfoRef;
class BreakpointInfoList : public std::vector<BreakpointInfoRef> {
public:
	BreakpointInfoList() {}
	~BreakpointInfoList() {}
	BreakpointInfoRef findById(uint64_t id);
	BreakpointInfoRef findByPendingBreakpoint(IDebugPendingBreakpoint2 * bp);
	BreakpointInfoRef findByBoundBreakpoint(IDebugBoundBreakpoint2 * bp);
	bool addItem(BreakpointInfoRef & bp) { push_back(bp); return true;  }
	bool removeItem(BreakpointInfoRef & bp);
};

// file related helper functions

bool fileExists(std::wstring fname);
std::wstring unquoteString(std::wstring s);
/// an MI argument without its quotes and with \" replaced by "; unquoted arguments as they are
std::wstring unquoteMIString(std::wstring s);
std::wstring quoteString(std::wstring s);
std::wstring fixPathDelimiters(std::wstring s);
std::wstring relativeToAbsolutePath(std::wstring s);
bool isAbsolutePath(std::wstring s);
std::wstring getCurrentDirectory();
/// get base name for file name, e.g. for "/dir/subdir/file.ext" return "file.ext"
std::wstring getBaseName(std::wstring fname);
/// get directory name for file, e.g. for "/dir/subdir/file.ext" return "/dir/subdir"
std::wstring getDirName(std::wstring fname);
/// get full name of executable of current process
std::wstring getExeName();

void testEngine();


enum LocalVariableKind {
	VAR_KIND_UNKNOWN, // unknown type
	VAR_KIND_THIS, // this pointer
	VAR_KIND_ARG, // function argument
	VAR_KIND_LOCAL, // stack variable
};

/// helper function converts BSTR string to std::wstring and frees original string
std::wstring fromBSTR(BSTR & bstr);

class LocalVariableInfo : public RefCountedBase {
private:
public:
	LocalVariableKind varKind;
	std::wstring varFullName;
	std::wstring varName;
	std::wstring varType;
	std::wstring varValue;
	bool expandable;
	bool readonly;
	void dumpMiVariable(WstringBuffer & buf, bool includeTypes, bool includeValues, bool fullSyntax);
	LocalVariableInfo() : varKind(VAR_KIND_UNKNOWN), expandable(false), readonly(false) {}
	virtual ~LocalVariableInfo() {}
};

typedef RefPtr<LocalVariableInfo> LocalVariableInfoRef;
class LocalVariableList : public std::vector<LocalVariableInfoRef> {
public:
	LocalVariableList() {}
	~LocalVariableList() {}
};

struct StackFrameInfo {
	DWORD threadId;
	int frameIndex;
	std::wstring address;
	std::wstring moduleName;
	std::wstring functionName;
	std::wstring sourceFileName;
	std::wstring sourceBaseName;
	int sourceLine;
	int sourceColumn;
	LocalVariableList args;
	StackFrameInfo()
		: threadId(0)
		, frameIndex(0)
		, sourceLine(0)
		, sourceColumn(0)
	{

	}
	void dumpMIFrame(WstringBuffer & buf, bool showLevel = false);
};

typedef std::vector<StackFrameInfo> StackFrameInfoVector;


struct IDebugProperty2;

class VariableObject : public RefCountedBase {
private:
	IDebugProperty2 * prop; // the evaluated value; owned
public:
	std::wstring name;
	std::wstring frame;
	std::wstring expr;
	std::wstring exp; // the name of a child among its parent's children
	std::wstring pathExpr; // an expression for the value (the evaluator's full name)
	std::wstring type;
	std::wstring value;
	int numChild;
	bool inScope;
	bool editable; // the value can be assigned (-var-assign)
	int radix; // 10, or 16 for the hexadecimal format (-var-set-format)
	std::wstring format; // the format set with -var-set-format
	void dumpVariableInfo(WstringBuffer & buf, bool forUpdate, bool includeValue = true);
	/// the evaluated value (NULL if not evaluated)
	IDebugProperty2 * getProperty() { return prop; }
	/// takes over a reference to the evaluated value
	void setProperty(IDebugProperty2 * p);
	VariableObject() : prop(NULL), numChild(0), inScope(true), editable(false), radix(10), format(L"natural") {}
	virtual ~VariableObject();
};

typedef RefPtr<VariableObject> VariableObjectRef;
class VariableObjectList : public std::vector<VariableObjectRef> {
public:
	VariableObjectList() {}
	~VariableObjectList() {}
	VariableObjectRef find(std::wstring frameAddress, std::wstring expr, int * pvarIndex = NULL);
	VariableObjectRef find(std::wstring name, int * pvarIndex = NULL);
	/// removes the variable object `name` and its children (names starting with `name` + "."); returns true if found
	bool remove(std::wstring name);
	/// removes the children of the variable object `name`
	void removeChildren(std::wstring name);
};
