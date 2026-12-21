// ROM files from the player's own zips (2026-12-21, ReSho64 #6): Setup keeps the MAME zips in the install's roms
// folder instead of unpacking them there, and writes roms/zips.txt saying which zip entry each ROM file is. The game
// unpacks what it needs into memory as it starts. A ROM file that exists on disk (a development tree, or an install
// made before this change) is read from disk as before.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

// Reads <rom_dir>/<set>/<file> (the path as the loaders always built it), from disk or from the zips.
bool romfs_read(const std::string& path, std::vector<uint8_t>& out);
// True if romfs_read would find it.
bool romfs_exists(const std::string& path);
