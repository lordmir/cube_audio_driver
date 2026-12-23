#ifndef _CUBE_RECORDING_CHIPS_H_
#define _CUBE_RECORDING_CHIPS_H_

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

#endif // _CUBE_RECORDING_CHIPS_H_
