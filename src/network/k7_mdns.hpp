#pragma once
#include <string>
namespace k7mdns {
// Call only after both local viewer sockets are listening. No credential data
// is ever passed to DNS-SD; authentication remains the pairing protocol's job.
void start(const std::string& address);
}
