#include "metrics.hpp"

namespace t5
{
bool Stopwatch::Start()
{
	return QueryPerformanceFrequency(&frequency_) != 0 && QueryPerformanceCounter(&start_) != 0;
}

bool Stopwatch::Stop()
{
	return QueryPerformanceCounter(&end_) != 0;
}

double Stopwatch::ElapsedMilliseconds() const
{
	if (frequency_.QuadPart == 0)
	{
		return 0.0;
	}
	return (static_cast<double>(end_.QuadPart - start_.QuadPart) * 1000.0) /
		   static_cast<double>(frequency_.QuadPart);
}
}
