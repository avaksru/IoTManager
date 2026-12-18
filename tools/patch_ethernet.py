import os
import sys

LIB_ETHERNET_DIR = None

def find_ethernet_dir():
    global LIB_ETHERNET_DIR
    if LIB_ETHERNET_DIR and os.path.exists(LIB_ETHERNET_DIR):
        return LIB_ETHERNET_DIR
    libdeps = None
    env_dir = None
    if "env" in globals():
        try:
            libdeps = env.subst("$PROJECT_LIBDEPS_DIR")
            env_dir = env.subst("$PIOENV")
        except Exception:
            pass
    if not libdeps:
        base = os.environ.get("PROJECT_LIBDEPS_DIR", os.path.join(os.path.dirname(__file__), "..", ".pio", "libdeps"))
        if os.path.exists(base):
            libdeps = base
    if not env_dir:
        env_dir = os.environ.get("PIOENV")

    if libdeps and env_dir:
        candidate = os.path.join(libdeps, env_dir, "Ethernet", "src")
        if os.path.exists(os.path.join(candidate, "EthernetClient.cpp")):
            LIB_ETHERNET_DIR = candidate
            return candidate
        try:
            for item in sorted(os.listdir(libdeps)):
                if item == env_dir or item.startswith(env_dir + "_"):
                    candidate = os.path.join(libdeps, item, "Ethernet", "src")
                    if os.path.exists(os.path.join(candidate, "EthernetClient.cpp")):
                        LIB_ETHERNET_DIR = candidate
                        return candidate
        except Exception:
            pass

    if libdeps:
        for root, dirs, files in os.walk(libdeps):
            if "EthernetClient.cpp" in files and "EthernetServer.cpp" in files:
                LIB_ETHERNET_DIR = root
                return root
    return None


def patch_file(path, marker, old, new):
    if not os.path.exists(path):
        print("[patch_ethernet] file not found: " + path)
        return False
    with open(path, "r") as f:
        content = f.read()
    if marker in content:
        print("[patch_ethernet] already patched: " + path)
        return True
    if old not in content:
        print("[patch_ethernet] expected text not found in: " + path)
        return False
    content = content.replace(old, new, 1)
    with open(path, "w") as f:
        f.write(content)
    print("[patch_ethernet] patched: " + path)
    return True


def patch_ethernet_library():
    eth_dir = find_ethernet_dir()
    if not eth_dir:
        print("[patch_ethernet] Ethernet library not found yet, skipping")
        return

    client_h = os.path.join(eth_dir, "Ethernet.h")
    client_cpp = os.path.join(eth_dir, "EthernetClient.cpp")
    server_cpp = os.path.join(eth_dir, "EthernetServer.cpp")

    # 1) Add detachSocket() to EthernetClient
    patch_file(
        client_h,
        "void detachSocket();",
        "\tvirtual void stop();\n\tvirtual uint8_t connected();",
        "\tvirtual void stop();\n\tvoid detachSocket();\n\tvirtual uint8_t connected();",
    )

    patch_file(
        client_cpp,
        "void EthernetClient::detachSocket()",
        "void EthernetClient::stop()",
        """void EthernetClient::detachSocket()
{
\tif (_sockindex < MAX_SOCK_NUM) {
\t\t_sockindex = MAX_SOCK_NUM;
\t}
}

void EthernetClient::stop()""",
    )

    # 2) Fix accept(): do not allow begin() to reuse the accepted socket.
    patch_file(
        server_cpp,
        "server_port[saved_sockindex] = 0;",
        "\tif (!listening) begin();\n\treturn EthernetClient(sockindex);",
        """\tif (!listening) {
\t\t// IoTManager patch: do not let begin() reuse the accepted socket,
\t\t// otherwise it would switch the active WebSocket connection back to LISTEN.
\t\tuint8_t saved_sockindex = sockindex;
\t\tif (saved_sockindex < MAX_SOCK_NUM) server_port[saved_sockindex] = 0xFFFF;
\t\tbegin();
\t\tif (saved_sockindex < MAX_SOCK_NUM) server_port[saved_sockindex] = 0;
\t}\n\treturn EthernetClient(sockindex);""",
    )


try:
    Import("env")
except Exception:
    pass

DHCP_OLD = """	// OPT - host name
	buffer[16] = hostName;
	buffer[17] = strlen(HOST_NAME) + 6; // length of hostname + last 3 bytes of mac address
	strcpy((char*)&(buffer[18]), HOST_NAME);

	printByte((char*)&(buffer[24]), _dhcpMacAddr[3]);
	printByte((char*)&(buffer[26]), _dhcpMacAddr[4]);
	printByte((char*)&(buffer[28]), _dhcpMacAddr[5]);

	//put data in W5100 transmit buffer
	_dhcpUdpSocket.write(buffer, 30);
"""

DHCP_NEW = """	//put data in W5100 transmit buffer
	_dhcpUdpSocket.write(buffer, 16);

	// OPT - host name (IoTManager patch: custom name from iotm_dhcp_hostname)
	if (iotm_dhcp_hostname[0]) {
		uint8_t nameLen = strlen(iotm_dhcp_hostname);
		buffer[0] = hostName;
		buffer[1] = nameLen;
		_dhcpUdpSocket.write(buffer, 2);
		_dhcpUdpSocket.write((const uint8_t*)iotm_dhcp_hostname, nameLen);
	} else {
		buffer[0] = hostName;
		buffer[1] = strlen(HOST_NAME) + 6; // length of hostname + last 3 bytes of mac address
		strcpy((char*)&(buffer[2]), HOST_NAME);
		printByte((char*)&(buffer[8]), _dhcpMacAddr[3]);
		printByte((char*)&(buffer[10]), _dhcpMacAddr[4]);
		printByte((char*)&(buffer[12]), _dhcpMacAddr[5]);
		_dhcpUdpSocket.write(buffer, 14);
	}
"""


def patch_dhcp_hostname():
    eth_dir = find_ethernet_dir()
    if not eth_dir:
        return
    dhcp_cpp = os.path.join(eth_dir, "Dhcp.cpp")
    if not os.path.exists(dhcp_cpp):
        return
    with open(dhcp_cpp, "r") as f:
        content = f.read()
    if "iotm_dhcp_hostname" in content:
        return
    if DHCP_OLD not in content:
        print("[patch_ethernet] DHCP host name block not found")
        return
    content = content.replace(DHCP_OLD, DHCP_NEW, 1)
    content = content.replace('#include "Dhcp.h"', '#include "Dhcp.h"\nchar iotm_dhcp_hostname[32] = "";', 1)
    with open(dhcp_cpp, "w") as f:
        f.write(content)
    print("[patch_ethernet] patched: " + dhcp_cpp)


if "env" in globals():
    patch_ethernet_library()
    patch_dhcp_hostname()
elif __name__ == "__main__":
    patch_ethernet_library()
    patch_dhcp_hostname()