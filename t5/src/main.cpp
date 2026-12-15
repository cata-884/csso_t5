#include <Windows.h>

#include <string>
#include <string_view>

namespace
{
void WriteUtf8Message(std::wstring_view message)
{
	const DWORD characterCount = static_cast<DWORD>(message.size());
	HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
	if (output == INVALID_HANDLE_VALUE || output == nullptr)
	{
		return;
	}

	DWORD mode = 0;
	if (GetConsoleMode(output, &mode) != 0)
	{
		DWORD written = 0;
		(void)WriteConsoleW(output, message.data(), characterCount, &written, nullptr);
		return;
	}

	const int byteCount = WideCharToMultiByte(
		CP_UTF8, WC_ERR_INVALID_CHARS, message.data(), characterCount, nullptr, 0, nullptr, nullptr);
	if (byteCount <= 0)
	{
		return;
	}

	std::string utf8(static_cast<std::size_t>(byteCount), '\0');
	if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, message.data(), characterCount,
							utf8.data(), byteCount, nullptr, nullptr) != byteCount)
	{
		return;
	}

	DWORD written = 0;
	(void)WriteFile(output, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
}
}

int wmain()
{
	WriteUtf8Message(L"T5 development environment initialized.\r\n");
	return 0;
}
