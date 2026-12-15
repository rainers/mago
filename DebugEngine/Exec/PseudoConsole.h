/*
   Licensed under the Apache License, Version 2.0.
   See the LICENSE text file for details.
*/

#pragma once

#include <new>

// Pseudo consoles (ConPTY, Windows 10 1809 and later): a launched process can get a console whose screen is sent as
// VT sequences to a pipe, and whose keyboard input is read from another pipe, like a pty on posix.
// The functions are loaded at run time: older systems get a console window instead.

// also loaded at run time (Vista and later): 32-bit builds target Windows XP

#ifndef PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE
#define PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE 0x00020016
#endif

#ifndef EXTENDED_STARTUPINFO_PRESENT
#define EXTENDED_STARTUPINFO_PRESENT 0x00080000
#endif

namespace PseudoConsole
{
    typedef HRESULT (WINAPI * CreateFunc)( COORD size, HANDLE hInput, HANDLE hOutput, DWORD dwFlags, void** phPC );
    typedef void (WINAPI * CloseFunc)( void* hPC );
    typedef BOOL (WINAPI * InitializeAttributeListFunc)( void* list, DWORD count, DWORD flags, SIZE_T* size );
    typedef BOOL (WINAPI * UpdateAttributeFunc)( void* list, DWORD flags, DWORD_PTR attribute, void* value, 
        SIZE_T size, void* previousValue, SIZE_T* returnSize );
    typedef void (WINAPI * DeleteAttributeListFunc)( void* list );

    // STARTUPINFOEX
    struct StartupInfoEx
    {
        STARTUPINFO StartupInfo;
        void*       AttributeList;
    };

    struct Api
    {
        CreateFunc                  Create;
        CloseFunc                   Close;
        InitializeAttributeListFunc InitializeAttributeList;
        UpdateAttributeFunc         UpdateAttribute;
        DeleteAttributeListFunc     DeleteAttributeList;

        Api()
        {
            HMODULE kernel32 = GetModuleHandleW( L"kernel32.dll" );
            Create = (CreateFunc) GetProc( kernel32, "CreatePseudoConsole" );
            Close = (CloseFunc) GetProc( kernel32, "ClosePseudoConsole" );
            InitializeAttributeList = (InitializeAttributeListFunc) GetProc( kernel32, "InitializeProcThreadAttributeList" );
            UpdateAttribute = (UpdateAttributeFunc) GetProc( kernel32, "UpdateProcThreadAttribute" );
            DeleteAttributeList = (DeleteAttributeListFunc) GetProc( kernel32, "DeleteProcThreadAttributeList" );
        }

        bool Available() const
        {
            return Create != NULL && Close != NULL && InitializeAttributeList != NULL && UpdateAttribute != NULL
                && DeleteAttributeList != NULL;
        }

    private:
        static FARPROC GetProc( HMODULE module, const char* name )
        {
            return module != NULL ? GetProcAddress( module, name ) : NULL;
        }
    };

    inline const Api& GetApi()
    {
        static Api api;
        return api;
    }

    // Creates a pseudo console from "COLSxROWS;INPUT-PIPE;OUTPUT-PIPE": the console reads the keyboard input from
    // the named pipe INPUT-PIPE and writes the screen to OUTPUT-PIPE. Returns NULL if it can't be created.
    inline void* CreateFromSpec( const wchar_t* spec )
    {
        const Api& api = GetApi();
        if ( spec == NULL || !api.Available() )
            return NULL;

        const wchar_t* sep1 = wcschr( spec, L';' );
        const wchar_t* sep2 = sep1 != NULL ? wcschr( sep1 + 1, L';' ) : NULL;
        if ( sep2 == NULL )
            return NULL;
        // COLSxROWS, nothing else before the first ';'
        wchar_t* end = NULL;
        long cols = wcstol( spec, &end, 10 );
        if ( end == spec || *end != L'x' )
            return NULL;
        const wchar_t* rowsStart = end + 1;
        long rows = wcstol( rowsStart, &end, 10 );
        if ( end == rowsStart || end != sep1 || cols <= 0 || rows <= 0 || cols > 0x7fff || rows > 0x7fff )
            return NULL;

        std::wstring inputPipe( sep1 + 1, sep2 );
        std::wstring outputPipe( sep2 + 1 );
        HANDLE hInput = CreateFileW( inputPipe.c_str(), GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL );
        HANDLE hOutput = CreateFileW( outputPipe.c_str(), GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL );
        void* hpc = NULL;

        if ( hInput != INVALID_HANDLE_VALUE && hOutput != INVALID_HANDLE_VALUE )
        {
            COORD size;
            size.X = (SHORT) cols;
            size.Y = (SHORT) rows;
            if ( FAILED( api.Create( size, hInput, hOutput, 0, &hpc ) ) )
                hpc = NULL;
        }

        // the console has its own copies
        if ( hInput != INVALID_HANDLE_VALUE )
            CloseHandle( hInput );
        if ( hOutput != INVALID_HANDLE_VALUE )
            CloseHandle( hOutput );

        return hpc;
    }

    // Closes a pseudo console: processes still attached to it end, the output pipe is closed after the rest
    // of the output.
    inline void Close( void* hpc )
    {
        if ( hpc != NULL && GetApi().Close != NULL )
            GetApi().Close( hpc );
    }

    struct CloseWhenEndsParams
    {
        void*   PseudoConsole;
        HANDLE  Process;
    };

    inline DWORD WINAPI CloseWhenEndsThreadProc( void* param )
    {
        CloseWhenEndsParams* params = (CloseWhenEndsParams*) param;
        WaitForSingleObject( params->Process, INFINITE );
        Close( params->PseudoConsole );
        CloseHandle( params->Process );
        delete params;
        return 0;
    }

    // Closes a pseudo console when the process has ended, on a thread of its own: closing it ends the processes
    // still attached to it (a detached debuggee keeps running), and ClosePseudoConsole can wait until the console
    // has written the rest of its output, so it must not block the debug loop.
    inline void CloseWhenProcessEnds( void* hpc, HANDLE hProcess )
    {
        if ( hpc == NULL )
            return;

        CloseWhenEndsParams* params = new (std::nothrow) CloseWhenEndsParams;
        HANDLE  hThread = NULL;
        if ( params != NULL )
        {
            params->PseudoConsole = hpc;
            params->Process = NULL;
            if ( DuplicateHandle( GetCurrentProcess(), hProcess, GetCurrentProcess(), &params->Process, 
                SYNCHRONIZE, FALSE, 0 ) )
            {
                hThread = CreateThread( NULL, 0, CloseWhenEndsThreadProc, params, 0, NULL );
            }
        }

        if ( hThread != NULL )
        {
            CloseHandle( hThread );
            return;
        }

        // no thread: close it now
        if ( params != NULL )
        {
            if ( params->Process != NULL )
                CloseHandle( params->Process );
            delete params;
        }
        Close( hpc );
    }

    // Creates a process attribute list that gives a process the pseudo console hpc (created by CreateFromSpec);
    // NULL on failure. Free it with FreeAttributeList.
    inline void* CreateAttributeList( void* hpc )
    {
        const Api& api = GetApi();
        SIZE_T  size = 0;
        api.InitializeAttributeList( NULL, 1, 0, &size );
        void*   list = malloc( size );
        if ( list == NULL )
            return NULL;
        if ( !api.InitializeAttributeList( list, 1, 0, &size ) )
        {
            free( list );
            return NULL;
        }
        if ( !api.UpdateAttribute( list, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, hpc, sizeof hpc, NULL, NULL ) )
        {
            api.DeleteAttributeList( list );
            free( list );
            return NULL;
        }
        return list;
    }

    inline void FreeAttributeList( void* list )
    {
        if ( list == NULL )
            return;
        GetApi().DeleteAttributeList( list );
        free( list );
    }
}
