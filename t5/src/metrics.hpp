#pragma once

#include <Windows.h>

namespace t5
{
class Stopwatch
{
public:
	bool Start();
	bool Stop();
	double ElapsedMilliseconds() const;

private:
	LARGE_INTEGER start_{};
	LARGE_INTEGER end_{};
	LARGE_INTEGER frequency_{};
};
}
