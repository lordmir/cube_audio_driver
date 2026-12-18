#ifndef CUBE_RECORDING_CHIPS_H
#define CUBE_RECORDING_CHIPS_H

#include <cstdint>
#include <vector>

namespace RegisterTest {

// A chip write: 'Y' (YM2612 part, register, value), 'P' (PSG byte in value) or 'R' (reset)
struct Write
{
	char kind;
	int part, reg, value;
	bool operator==(const Write&) const = default;
};

extern std::vector<Write> writes;

}

#endif
