#pragma once

// Hack: expose EthernetClient private members so we can transfer socket
// ownership. The Paul Stoffregen Ethernet library does not support move
// semantics; without this, the destructor of a copied EthernetClient closes
// the W5500 socket and breaks long-lived WebSocket connections.
#define private public
#include <Ethernet.h>
#undef private
