#pragma once

#include "catacharset.h"
#include "platform_win.h"
#include <shellapi.h>

#include <memory>
#include <string>
#include <vector>

inline std::vector<std::string> windows_utf8_arguments()
{
    int count = 0;
    std::unique_ptr<wchar_t *, decltype( &LocalFree )> args(
        CommandLineToArgvW( GetCommandLineW(), &count ), &LocalFree );
    std::vector<std::string> result;
    if( args ) {
        result.reserve( count );
        for( int i = 0; i < count; ++i ) {
            result.push_back( wstr_to_utf8( args.get()[i] ) );
        }
    }
    return result;
}
