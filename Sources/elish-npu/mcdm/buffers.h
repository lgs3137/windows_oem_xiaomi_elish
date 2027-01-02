#pragma once
// Private allocation data is copied across the DDI. No process pointers.
struct HvxAlloc { unsigned magic, bytes; };
constexpr unsigned HvxAllocTag=0x48565801, HvxLimit=4u<<20;

// Offsets relative to the corresponding VidMm allocation, never host addresses.
enum : unsigned { HvxCopy=1, HvxMatMul=2, HvxReduce=3, HvxVector=4 };
struct HvxPacket { unsigned op, length, offset[4]; };

struct HvxDma { unsigned tag,serial,op; unsigned char data[49152]; };
struct HvxReply { unsigned tag,serial,length; long status; unsigned char data[32768]; };

// Read-only KMT adapter query, distinct from segment residency.
struct HvxMemory { unsigned abi, vectorOps; unsigned long long liveBytes; };
