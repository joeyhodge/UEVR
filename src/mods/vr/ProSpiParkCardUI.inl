#pragma once
#include "ProSpiParkCard.hpp"

namespace uevr::prospi::matchday {
inline bool exchange_card(State& md, unsigned park, bool legacy, const char* name, bool write) noexcept try {
    if (!name || !ParkCard::safe_name(name) || park>=tv::park_count(legacy)) { return false; }
    const auto folder=profiles::active()/"prospi_matchday";
    if (write) { std::filesystem::create_directories(folder); }
    const auto attributes=GetFileAttributesW(folder.c_str());
    if (attributes==INVALID_FILE_ATTRIBUTES || (attributes&FILE_ATTRIBUTE_REPARSE_POINT)) { return false; }
    const auto file=folder/("park-"+std::string(name)+".txt");
    std::string output;
    if (write) {
        const auto card=ParkCard::capture(md,park,legacy);
        if (!card) { return false; }
        output=card->encode_for(park,legacy);
        if (output.empty() || output.size()>ParkCard::max_bytes) { return false; }
    }
    // No overwrite and no following a file link. Always bound the actual read,
    // even if the file was replaced between selection and import.
    const auto handle=CreateFileW(file.c_str(),write?GENERIC_WRITE:GENERIC_READ,0,nullptr,
        write?CREATE_NEW:OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
    if (handle==INVALID_HANDLE_VALUE) { return false; }
    std::array<char,ParkCard::max_bytes+1> bytes;
    BY_HANDLE_FILE_INFORMATION info{};
    DWORD copied{};
    const bool ok=GetFileType(handle)==FILE_TYPE_DISK && GetFileInformationByHandle(handle,&info) &&
        !(info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)) &&
        (write ? WriteFile(handle,output.data(),DWORD(output.size()),&copied,nullptr) && copied==output.size() :
            !info.nFileSizeHigh && info.nFileSizeLow<=ParkCard::max_bytes &&
            ReadFile(handle,bytes.data(),DWORD(bytes.size()),&copied,nullptr) && copied==info.nFileSizeLow);
    if (!CloseHandle(handle) || !ok) { return false; }
    if (write) { return true; }
    const auto card=ParkCard::parse({bytes.data(),copied},park,legacy);
    return card && card->apply(md,park,legacy);
} catch (...) { return false; }

inline void edit_card(State& md, bool legacy) {
    const auto park=md.stand.park.load();
    if (park>=tv::park_count(legacy) || !ImGui::TreeNode("Share this park")) { return; }
    static char name[33]="Home";
    static unsigned confirmed=seats::unknown;
    static const char* result="";
    ImGui::TextWrapped("One edition, one park (%u). Includes saved seats, favorite and applicable TV trims. No controller or rendering settings. Import replaces these rows; save profile to keep.",park);
    if (ImGui::InputText("Package name",name,sizeof(name))) { confirmed=seats::unknown; result=""; }
    if (ImGui::Button("Export new park file")) {
        result=exchange_card(md,park,legacy,name,true) ? "Saved in prospi_matchday." : "Check name, permissions or existing file.";
    }
    bool allow=confirmed==park;
    if (ImGui::Checkbox("Replace this park's saved rows",&allow)) { confirmed=allow?park:seats::unknown; }
    if (allow && ImGui::Button("Import park file")) {
        confirmed=seats::unknown;
        result=exchange_card(md,park,legacy,name,false) ? "Imported." : "Invalid, busy or mismatched park. No rows changed.";
    }
    if (*result) { ImGui::TextWrapped("%s",result); }
    ImGui::TreePop();
}
} // namespace uevr::prospi::matchday
