// The Nintendo Switch's network: not yet -- every call does nothing (no online play), as a GameCube build without the
// network. (libnx has BSD sockets, as Network/Linux uses, for when it's wanted: socketInitializeDefault first.)
#if PLATFORM_SWITCH

#include "Network/Network.h"

#include "Log.h"


#include <stdio.h>

void NET_Initialize() {}
void NET_Shutdown() {}
void NET_Update() {}

bool NET_IsActive()
{
    return false;
}

SocketHandle NET_SocketCreate()
{
    return -1;
}

void NET_SocketBind(SocketHandle socketHandle, uint32_t ipAddr, uint16_t port) {}

int32_t NET_SocketRecv(SocketHandle socketHandle, char* buffer, uint32_t size)
{
    return -1;
}

int32_t NET_SocketRecvFrom(SocketHandle socketHandle, char* buffer, uint32_t size, uint32_t& addr, uint16_t& port)
{
    return -1;
}

int32_t NET_SocketSendTo(SocketHandle socketHandle, const char* buffer, uint32_t size, uint32_t addr, uint16_t port)
{
    return -1;
}

void NET_SocketClose(SocketHandle socketHandle) {}
void NET_SocketSetBlocking(SocketHandle socketHandle, bool blocking) {}
void NET_SocketSetBroadcast(SocketHandle socketHandle, bool broadcast) {}

void NET_SocketGetIpAndPort(SocketHandle socketHandle, uint32_t& ipAddr, uint16_t& port)
{
    ipAddr = 0;
    port = 0;
}

uint32_t NET_IpStringToUint32(const char* ipString)
{
    unsigned a = 0, b = 0, c = 0, d = 0;
    if (sscanf(ipString, "%u.%u.%u.%u", &a, &b, &c, &d) != 4) return 0;
    return (a & 255) << 24 | (b & 255) << 16 | (c & 255) << 8 | (d & 255);
}

void NET_IpUint32ToString(uint32_t ipUint32, char* outIpString)
{
    sprintf(outIpString, "%u.%u.%u.%u", unsigned(ipUint32 >> 24), unsigned(ipUint32 >> 16 & 255),
            unsigned(ipUint32 >> 8 & 255), unsigned(ipUint32 & 255));
}

uint32_t NET_GetIpAddress()
{
    return 0;
}

uint32_t NET_GetSubnetMask()
{
    return 0;
}

#endif
