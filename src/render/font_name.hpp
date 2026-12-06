#pragma once

// A font file's own family name, and a copy of a file with one written in: a subset can be stripped
// of its `name` table along with its `cmap`, and then no text engine can look it up by name at all.
// GDI+ draws such a file perfectly well by glyph index -- its rasteriser only wants the outlines --
// but every GDI+ text call asks for a `Font`, and a `Font` needs a family, so the store adds the
// family the document wrote to a copy of the bytes before it hands them over.

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ofd::render {

// The family name `ttf` carries in its `name` table, in the encodings a text engine reads (Windows
// Unicode, or Unicode itself); empty when the file has no `name` table, no family record, or cannot
// be read as an sfnt file at all.
std::string font_family_name(std::span<const std::byte> ttf);

// `ttf` with a `name` table that answers `family`. Empty when nothing needed writing: the file
// already names a family, `family` is empty, or the bytes are not an sfnt file that can be read. A
// file whose `name` table exists but names no family has it replaced, because two `name` tables would
// leave two answers to one question.
//
// Every other table is copied byte for byte, the directory is rebuilt in tag order with the offsets
// and checksums an sfnt file is read by, and `head`'s `checkSumAdjustment` is recomputed -- a font a
// tool will not take is worse than no font at all.
std::vector<std::byte> font_with_family_name(std::span<const std::byte> ttf,
                                             std::string_view family);

}  // namespace ofd::render
