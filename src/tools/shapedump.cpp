// Renders every frame of one shape into a PNG contact sheet, to check the
// shape decoder against the original game's rendering.
//
// Usage: shapedump <archive.FLX | file.SHP> <shape#> <palette.PAL> <out.png>
//        shapedump <archive.FLX> <shape# | all> <palette.PAL> <out_dir> --frames
//
// With --frames, each frame is a PNG of its own, transparent round the
// sprite: <out_dir>/<shape>/<frame>.png (shape on 4 digits, frame on 3), and
// <out_dir>/index.csv lists them (shape,frame,width,height,xoff,yoff: the
// anchor inside the frame). Empty and malformed frames are left out. The
// sprite upscaler (tools/upscale) starts from them.

#include "core/flex.hpp"
#include "core/palette.hpp"
#include "core/png_writer.hpp"
#include "core/shape.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <string>

using namespace crusader;

namespace {

// Writes every frame of the archive's shape `only` (all of them when < 0) to
// out_dir, one PNG a frame, and the index. Returns the number of frames written.
std::size_t dump_frames(const std::filesystem::path& archive, long only, const Palette& palette,
                        const std::filesystem::path& out_dir) {
    const auto flex = FlexArchive::open(archive);
    const auto layout = layout_for_archive(archive.filename().string());
    std::filesystem::create_directories(out_dir);
    std::FILE* index = std::fopen((out_dir / "index.csv").string().c_str(), "w");
    if (!index) throw std::runtime_error("cannot write " + (out_dir / "index.csv").string());
    std::fprintf(index, "shape,frame,width,height,xoff,yoff\n");
    std::size_t written = 0, bad = 0;
    const std::size_t first = only < 0 ? 0 : static_cast<std::size_t>(only);
    const std::size_t last = only < 0 ? flex.count() : first + 1;
    for (std::size_t s = first; s < last && s < flex.count(); ++s) {
        const auto bytes = flex.entry(s);
        if (bytes.empty()) continue;
        Shape shape;
        try {
            shape = Shape::parse(bytes, layout, true);
        } catch (const std::exception&) {
            ++bad;
            continue;
        }
        bad += shape.bad_frames();
        char dir_name[16];
        std::snprintf(dir_name, sizeof dir_name, "%04zu", s);
        const auto dir = out_dir / dir_name;
        for (std::size_t f = 0; f < shape.frames().size(); ++f) {
            const ShapeFrame& fr = shape.frames()[f];
            if (fr.width <= 0 || fr.height <= 0 || !fr.runs_match_width()) continue;
            Surface8 img(fr.width, fr.height, kTransparentIndex);
            fr.draw(img, fr.xoff, fr.yoff);
            char name[16];
            std::snprintf(name, sizeof name, "%03zu.png", f);
            std::filesystem::create_directories(dir);
            write_png(dir / name, img, palette, kTransparentIndex);
            std::fprintf(index, "%zu,%zu,%d,%d,%d,%d\n", s, f, fr.width, fr.height, fr.xoff, fr.yoff);
            ++written;
        }
    }
    std::fclose(index);
    std::printf("%zu frames -> %s (%zu malformed shapes or frames skipped)\n", written, out_dir.string().c_str(),
                bad);
    return written;
}

}  // namespace

int main(int argc, char** argv) {
    const bool frames_mode = argc == 6 && std::strcmp(argv[5], "--frames") == 0;
    if (argc != 5 && !frames_mode) {
        std::fprintf(stderr,
                     "usage: shapedump <archive.FLX> <shape#> <palette.PAL> <out.png>\n"
                     "       shapedump <archive.FLX> <shape#|all> <palette.PAL> <out_dir> --frames\n");
        return 2;
    }
    try {
        if (frames_mode) {
            const long only = std::strcmp(argv[2], "all") == 0 ? -1 : std::stol(argv[2], nullptr, 0);
            return dump_frames(argv[1], only, Palette::load(argv[3]), argv[4]) ? 0 : 1;
        }
        // A lone .SHP file (MOUSE.SHP) is a shape by itself; <shape#> is ignored.
        const std::filesystem::path path = argv[1];
        const bool lone = path.extension() == ".SHP" || path.extension() == ".shp";
        const auto bytes = lone ? read_file(path) : std::vector<std::uint8_t>{};
        const auto flex = lone ? FlexArchive{} : FlexArchive::open(path);
        const auto shape = Shape::parse(lone ? std::span<const std::uint8_t>(bytes) : flex.entry(std::stoul(argv[2])),
                                        layout_for_archive(path.filename().string()));
        const auto palette = Palette::load(argv[3]);
        const auto& frames = shape.frames();
        if (frames.empty()) {
            std::fprintf(stderr, "shape has no frames\n");
            return 1;
        }

        // Grid of cells large enough for any frame, each drawn at its anchor.
        int max_left = 0, max_right = 0, max_up = 0, max_down = 0;
        for (const auto& f : frames) {
            max_left = std::max(max_left, f.xoff);
            max_right = std::max(max_right, f.width - f.xoff);
            max_up = std::max(max_up, f.yoff);
            max_down = std::max(max_down, f.height - f.yoff);
        }
        const int cell_w = max_left + max_right + 2;
        const int cell_h = max_up + max_down + 2;
        const int cols = std::min<int>(16, static_cast<int>(frames.size()));
        const int rows = (static_cast<int>(frames.size()) + cols - 1) / cols;

        Surface8 sheet(cell_w * cols, cell_h * rows, kTransparentIndex);
        for (std::size_t i = 0; i < frames.size(); ++i) {
            const int cx = static_cast<int>(i % cols) * cell_w + 1 + max_left;
            const int cy = static_cast<int>(i / cols) * cell_h + 1 + max_up;
            frames[i].draw(sheet, cx, cy);
        }
        write_png(argv[4], sheet, palette, kTransparentIndex);
        std::printf("%zu frames -> %s (%dx%d)\n", frames.size(), argv[4], sheet.width, sheet.height);
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
}
