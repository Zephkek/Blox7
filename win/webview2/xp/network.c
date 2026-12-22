#include <winsock2.h>
#include <ws2tcpip.h>

#include "b7xp.h"

PCSTR WSAAPI b7_inet_ntop(INT family, LPCVOID address, PSTR out, size_t room) {
    union {
        SOCKADDR any;
        SOCKADDR_IN four;
        SOCKADDR_IN6 six;
    } at = {0};
    DWORD size = 0, length = (DWORD)room;
    at.any.sa_family = (ADDRESS_FAMILY)family;
    if (family == AF_INET) {
        size = sizeof at.four;
        memcpy(&at.four.sin_addr, address, sizeof at.four.sin_addr);
    } else if (family == AF_INET6) {
        size = sizeof at.six;
        memcpy(&at.six.sin6_addr, address, sizeof at.six.sin6_addr);
    } else {
        SYSTEM("ws2_32.dll", WSASetLastError)(WSAEAFNOSUPPORT);
        return NULL;
    }
    return SYSTEM("ws2_32.dll", WSAAddressToStringA)(&at.any, size, NULL, out, &length) ? NULL : out;
}
