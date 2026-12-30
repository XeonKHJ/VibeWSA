#include "pch.h"
#include "CliOptions.h"
#include "WindowHostApp.h"

int wmain(int argc, wchar_t** argv)
{
    std::cout << std::unitbuf;
    std::cerr << std::unitbuf;
    if (!::SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2))
    {
        std::cerr << "SetProcessDpiAwarenessContext failed: " << ::GetLastError() << '\n';
        return 1;
    }
    std::set_terminate([] {
        try
        {
            if (const auto error = std::current_exception())
            {
                std::rethrow_exception(error);
            }
        }
        catch (const std::exception& exception)
        {
            std::cerr << "fatal terminate: " << exception.what() << '\n';
        }
        catch (...)
        {
            std::cerr << "fatal terminate: unknown exception\n";
        }
        ::ExitProcess(3);
    });

    CliOptions options;
    try
    {
        options = ParseCliOptions(argc, argv);
    }
    catch (const std::exception& error)
    {
        if (std::string(error.what()) == "help")
        {
            return 2;
        }
        std::cerr << "argument error: " << error.what() << '\n';
        PrintUsage();
        return 2;
    }

    winrt::init_apartment(winrt::apartment_type::single_threaded);
    try
    {
        return RunWindowHostApp(options);
    }
    catch (const winrt::hresult_error& error)
    {
        std::wcerr << L"fatal WinUI error 0x" << std::hex << error.code()
                   << L": " << error.message().c_str() << L'\n';
        return 1;
    }
}
