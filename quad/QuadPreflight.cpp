// Optional developer tool. Read the original executable as data; never load
// or execute it. An image match is not permission to enter Quad in a game.
#define NOMINMAX
#include "QuadLink52.hpp"
#include "Quad532.hpp"
#include "Quad54.hpp"
#include "QuadLink57.hpp"
#include "Quad427.hpp"
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <vector>

using namespace uevr::quadview;

namespace {
class DiskImage {
    std::ifstream file;
    size_t length{};
    uint32_t headers{};
    std::vector<IMAGE_SECTION_HEADER> sections;

    bool raw(size_t offset, void* dst, size_t count) {
        if (offset > length || count > length-offset) { return false; }
        return bool(file.seekg(offset).read(static_cast<char*>(dst),count));
    }

public:
    uintptr_t base{};
    size_t size{};

    bool open(const wchar_t* name) {
        file.open(std::filesystem::path{name},std::ios::binary|std::ios::ate);
        const auto end = file.tellg();
        if (end <= 0) { return false; }
        length = size_t(end);
        IMAGE_DOS_HEADER dos{};
        IMAGE_NT_HEADERS64 nt{};
        if (!raw(0,&dos,sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE ||
            dos.e_lfanew < int(sizeof(dos)) || !raw(dos.e_lfanew,&nt,sizeof(nt)) ||
            nt.Signature != IMAGE_NT_SIGNATURE || nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
            nt.FileHeader.SizeOfOptionalHeader != sizeof(nt.OptionalHeader) ||
            nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
            !nt.FileHeader.NumberOfSections || nt.FileHeader.NumberOfSections > 96) { return false; }
        base = nt.OptionalHeader.ImageBase;
        size = nt.OptionalHeader.SizeOfImage;
        headers = nt.OptionalHeader.SizeOfHeaders;
        sections.resize(nt.FileHeader.NumberOfSections);
        const size_t table = size_t(dos.e_lfanew)+sizeof(nt), bytes = sections.size()*sizeof(sections[0]);
        if (!base || !size || base > UINTPTR_MAX-size || headers > length || headers > size ||
            table+bytes > headers || !raw(table,sections.data(),bytes)) { return false; }
        for (const auto& s : sections) {
            if (s.SizeOfRawData && (s.PointerToRawData < headers || s.PointerToRawData > length ||
                s.SizeOfRawData > length-s.PointerToRawData)) { return false; }
        }
        return true;
    }

    bool operator()(uintptr_t va,void* dst,size_t n) {
        if (va < base || va-base >= size || !n || n > size-(va-base)) { return false; }
        const auto rva = va-base;
        if (rva < headers) { return n <= headers-rva && raw(rva,dst,n); }
        for (const auto& s : sections) {
            if (rva < s.VirtualAddress) { continue; }
            const auto offset = rva-s.VirtualAddress;
            if (offset >= s.Misc.VirtualSize) { continue; }
            return offset < s.SizeOfRawData && n <= s.SizeOfRawData-offset && n <= s.Misc.VirtualSize-offset &&
                raw(s.PointerToRawData+offset,dst,n);
        }
        return false;
    }
};

bool review(const wchar_t* path) {
    DiskImage file;
    if (!file.open(path)) { return false; }
    DWORD unused{};
    const auto n = GetFileVersionInfoSizeW(path,&unused);
    if (!n || n > 4*1024*1024) { return false; }
    std::vector<unsigned char> ver(n);
    void* data{};
    UINT bytes{};
    if (!GetFileVersionInfoW(path,0,n,ver.data()) || !VerQueryValueW(ver.data(),L"\\",&data,&bytes) ||
        !data || bytes < sizeof(VS_FIXEDFILEINFO)) { return false; }
    VS_FIXEDFILEINFO info{};
    std::memcpy(&info,data,sizeof(info));
    const unsigned major=HIWORD(info.dwFileVersionMS), minor=LOWORD(info.dwFileVersionMS), patch=HIWORD(info.dwFileVersionLS);
    if (info.dwSignature != VS_FFI_SIGNATURE) { return false; }
    const bool product = shipping427::product_metadata(major);
    if (product || version_matches(Image::shipping427,major,minor,patch)) {
        const auto a = shipping427::discover(file.base,file.size,file,product ?
            unwind::Sections::primary_image : unwind::Sections::standard);
        if (!a) { std::puts("No verified 4.27.2 image. Stay in Native."); return !product; }
        std::printf("4.27.2 static base matched. Still requires live Native proof.\n"
                    "  TAA and exposure         %s\n  TAA history and driver   %s\n",
                    a->legacy_optics ? "matched" : "unverified", a->temporal_capable() ? "matched" : "unverified");
        return true;
    }
    if (major != 5 || minor > 7) { return false; }
    const auto pe = unwind::layout(file.base,file.size,file);
    if (!pe) { return false; }
    const auto spec = indexed::requirements(minor);
    std::printf("UE5.%u.%u - offline only; not gameplay verification\n", minor,patch);
    if (spec.builder == indexed::Construction::single) {
        std::puts(indexed::missing_layout(minor));
        return true;
    }

    const auto code = [&](uintptr_t rva,auto& dst) {
        return pe->code.covers(rva,sizeof(dst)) && file(file.base+rva,&dst,sizeof(dst));
    };
    // The partial groups are useful for choosing the next source/binary
    // comparison. They do not relax any requirement in discover().
    const auto group = [](const char* name, std::initializer_list<uintptr_t> anchors) {
        const auto hits = std::count_if(anchors.begin(),anchors.end(),[](auto p){ return p!=0; });
        std::printf("  %-24s %zu/%zu anchors\n",name,size_t(hits),anchors.size());
    };
    bool base_match{}, linked_match{};
    const auto report = [](const char* name, bool matches) {
        std::printf("  %-24s %s\n",name,matches ? "matched" : "unverified");
    };
    const auto collect = [&](auto& s) {
        bool ambiguous{};
        if (unwind::visit(file.base,*pe,file,[&](auto r,auto len) {
                ambiguous = !s.collect(r,len,code);
                return !ambiguous;
            })) { return true; }
        std::puts(ambiguous ? "  Conflicting or invalid candidate; comparison stopped." :
            "  Incomplete or nonstandard unwind ranges; comparison stopped.");
        return false;
    };
    if (spec.all_views) {
        std::puts("  Require empty source AllViews, ordered renderer-owned prefix; exclude custom passes.");
        if (spec.depth_target) { std::puts("  Separate depth target; do not reuse 5.4 family offsets."); }
    }
    const auto indexed_groups = [&](const auto& s,const auto& check) {
        group("player and views",{s.client,s.destroy_client,s.draw,s.tail,s.player,s.release,s.calc,s.init,
            s.view,s.matrices,s.origin,s.frustum});
        group("viewport and texture",{s.viewport,s.destroy,s.getter,s.create,s.texture,s.rhi,s.common.native});
        group("submission",{s.common.end,s.common.checked,s.common.flush});
        report("viewport dispatch",check.dispatch());
        report("indexed player",check.player());
        report("geometry and culling",check.geometry());
        report("paired exposure",check.exposure());
        report("screen driver",check.driver()!=0);
        report("viewport getter",check.viewport()!=0);
        report("texture owner",check.texture()!=0);
    };
    const auto report54 = [&]<Image Build>() {
        shipping54::Sites<Build> s{};
        if (!collect(s)) { return false; }
        const shipping54::Review<Build,DiskImage> check{file.base,*pe,file,s};
        indexed_groups(s,check);
        report("per-view vignette",check.optics());
        group("renderer view copies",{s.from_init,s.from_view,s.init_info});
        report("direct Present",shipping52::submission<shipping54::Patch<Build>::submission>(s.common,*pe,code).has_value());
        const auto a = shipping54::discover<Build>(file.base,file.size,file);
        base_match = a.has_value();
        if constexpr (Build==Image::shipping542) {
            report("planar renderer",a && a->planar.construct);
        }
        if (a) { report("TAA/TSR constructor",a->temporal_capable()); }
        return true;
    };
    if (version_matches(Image::shipping542,major,minor,patch)) {
        if (!report54.template operator()<Image::shipping542>()) { return false; }
    } else if (version_matches(Image::shipping544,major,minor,patch)) {
        if (!report54.template operator()<Image::shipping544>()) { return false; }
    } else if (shipping532::applicable(major,minor,patch)) {
        shipping532::Sites s{};
        if (!collect(s)) { return false; }
        indexed_groups(s,shipping532::Review<DiskImage>{file.base,*pe,file,s});
        report("direct Present",shipping52::submission<shipping52::Submission::ue532>(s.common,*pe,code).has_value());
        const auto a = shipping532::discover(file.base,file.size,file);
        base_match = a.has_value();
        if (a) { report("TAA/TSR constructor",a->temporal_capable()); }
    } else if (spec.builder == indexed::Construction::after_extensions) {
        std::puts("Compare 5.2: extensions before builder; paired exposure; mono culling; scalar SRV");
        shipping52::Sites s{};
        if (!collect(s)) { return false; }
        group("player and views",{s.draw,s.calc_body,s.init_body,s.ctor,s.matrices,s.origin});
        group("viewport and texture",{s.viewport,s.destroy,s.getter,s.texture,s.rhi,s.native});
        group("submission",{s.end,s.checked,s.flush});
        if (s.end && s.checked && s.flush) {
            if (shipping52::submission(s,*pe,code)) {
                std::puts("  Full 5.2 direct Present chain matched (texture owner still separate).");
            } else { std::puts("  Submission anchors alone did not prove the direct Present chain."); }
        }
        if (version_matches(Image::shipping52,major,minor,patch)) {
            const auto a = shipping52::discover(file.base,file.size,file);
            base_match = a.has_value();
            if (a) { report("TAA/TSR constructor",a->temporal_capable()); }
            linked_match = a && linked52::discover(*a,file.base,file.size,file).has_value();
        }
    } else {
        std::puts("Compare 5.7: extensions inside builder; explicit exposure; tracked SRV");
        shipping57::Candidates s{};
        if (!collect(s)) { return false; }
        if (!s.select_shape()) { std::puts("  Partial or mixed 5.7 shapes. Stay in Native."); return true; }
        const auto& b = s.build;
        group("player and views",{b.draw,b.allocate,b.ctor,b.origin,b.local_view_return,s.store});
        group("viewport",{s.viewport_create,s.viewport_destroy,b.viewport_getter});
        group("submission",{b.present,s.end,s.checked,b.flush});
        const auto& p = b.planar;
        group("planar",{p.construct,p.destroy,p.check,p.second,p.uniform,p.visible});
        if (version_matches(Image::shipping57,major,minor,patch)) {
            const auto a = shipping57::discover(file.base,file.size,file);
            base_match = a.has_value();
            if (a && a->shape57 != Shape57::contiguous) {
                std::puts(a->shape57 == Shape57::chained_extended_draw ?
                    "  Chained constructor, extended Draw verified." : "  Chained constructor, classic Draw verified.");
            }
            linked_match = a && linked57::discover(*a,file.base,file.size,file).has_value();
        }
    }
    if (!base_match) {
        std::puts("No verified image. Stay in Native.");
    } else {
        std::puts("Static base matched. Still requires live Native proof.");
        if (minor==2 || minor==7) { std::puts(linked_match ? "Static linked sites matched." : "No linked match."); }
    }
    return true;
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) { std::puts("Usage: quad-preflight <Win64 Shipping EXE> [...]"); return 2; }
    int failures{};
    for (int i=1;i<argc;++i) {
        std::printf("[%d] ",i);
        if (!review(argv[i])) {
            std::puts("Unreadable, ambiguous or unsupported 4.27.2 / UE5.0-5.7 image. Stay in Native.");
            ++failures;
        }
    }
    return failures ? 1 : 0;
}
