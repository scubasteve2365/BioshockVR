// BioShockVR. Copyright (c) 2026 scubasteve2365. MIT licence.
// One-tick event list, written to the log after the tick so it doesn't slow the tick down much.
#pragma once
extern bool g_trace;
void TraceAdd(const char* fmt, ...);
void TraceFlush();
#define Trace(...) do { if (g_trace) TraceAdd(__VA_ARGS__); } while (0)
