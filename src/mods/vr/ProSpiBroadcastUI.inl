#pragma once

namespace uevr::prospi::matchday {

inline void edit_recent(Stand& stand, unsigned park) {
    if (!ImGui::TreeNode("Pin previous camera")) { return; }
    const auto request=[&](Command cmd, unsigned id=0) {
        stand.post(cmd,trace::Recorder::clock_ns(),park,id);
    };
    if (!stand.recording.load()) {
        if (ImGui::Button("Remember last 8 cuts")) { request(Command::remember); }
        ImGui::TextWrapped("Start on a steady shot. Remembers the game camera before each cut, even while seated. No headset motion or files.");
    } else {
        if (ImGui::Button("Stop and forget views")) { request(Command::forget); }
        std::array<broadcast::Entry,broadcast::capacity> rows{};
        {
            std::scoped_lock guard{stand.edit};
            if (stand.recording.load() && stand.park.load()==park) { rows=stand.history.rows; }
        }
        unsigned n{};
        for (const auto& row:rows) {
            if (!row.id) { continue; }
            ImGui::PushID(int(row.id));
            const auto& p=row.pose;
            ImGui::Text("#%u  %.1f, %.1f, %.1f m  |  yaw %.0f, tilt %.0f",row.id,
                p.pos[0]*.01f,p.pos[1]*.01f,p.pos[2]*.01f,p.rotation[1],p.rotation[0]);
            if (ImGui::Button(n++==0 ? "Pin previous camera" : "Pin view")) { request(Command::recent,row.id); }
            ImGui::SameLine();
            if (ImGui::Button("Discard")) { request(Command::discard,row.id); }
            ImGui::PopID();
        }
        if (!n) { ImGui::TextDisabled("Waiting for a usable completed shot."); }
        ImGui::TextWrapped("Inspect the pin first, then store it in a Custom or dugout slot below. Out-of-range poses are skipped, not tested for collisions.");
    }
    ImGui::TreePop();
}

inline void edit_director(Stand& stand, unsigned park, bool legacy) {
    using namespace broadcast;
    const auto request=[&](Command cmd, unsigned id=0) {
        stand.post(cmd,trace::Recorder::clock_ns(),park,id);
    };
    if (stand.mode.load()==Mode::smart) {
        ImGui::TextDisabled("%s",stand.active.load() ? "Smart Director: seated" : "Smart Director: game camera");
        if (!stand.active.load() && ImGui::Button("Resume at next pitch")) { request(Command::resume); }
        const auto step=stand.playing.load();
        if (step<steps) {
            ImGui::Text("Rotation slot %u / %u",step+1,steps);
            if (ImGui::Button("Previous in rotation")) { request(Command::previous); }
            ImGui::SameLine();
            if (ImGui::Button("Next in rotation")) { request(Command::next); }
            for (unsigned i=0;i<steps;++i) {
                if (i) { ImGui::SameLine(); }
                ImGui::PushID(int(i));
                char number[]{char('1'+i),0};
                if (ImGui::Button(number)) { request(Command::step,i); }
                ImGui::PopID();
            }
        }
    }
    if (!ImGui::TreeNode("Smart Broadcast Director / Stadium Fan")) { return; }
    Plan plan;
    std::array<bool,count> available{};
    unsigned favorite{};
    {
        std::scoped_lock guard{stand.edit};
        const auto& cfg=stand.setup(legacy,park);
        const auto& lib=stand.library(legacy);
        favorite=lib.favorite(park);
        plan=cfg.plan;
        for (unsigned i=0;i<count;++i) { available[i]=cfg.lookup(lib,park,i,legacy).valid; }
    }
    const auto previous=plan;
    constexpr const char* styles[]{"Traditional TV - behind pitcher","Immersive - field level",
        "Premium - favorite + live play","Cinematic - premium behind home","Stadium Fan - keep favorite"};
    constexpr const char* returns[]{"Next verified TV pitch","Next eligible live cut","Only when I resume"};
    constexpr const char* rotations[]{"Off","Manual / inning slots","Next pitching sequence"};
    int style=int(plan.style), resume=int(plan.resume), rotation=int(plan.rotation);
    if (ImGui::Combo("Starting style",&style,styles,int(std::size(styles)))) {
        plan.preset(Style(style)); resume=int(plan.resume);
    }
    ImGui::TextWrapped("Seat on verified TV pitches. Otherwise the game and Mode 3 direct the shot, except for the situations you keep below.");
    auto keep=[&](const char* text,unsigned mask) {
        bool checked=(plan.hold & mask)!=0;
        if (ImGui::Checkbox(text,&checked)) { plan.hold^=mask; }
    };
    keep("Stay seated for live ball follow",live_action);
    keep("Stay seated for presentation shots",presentations);
    keep("Stay seated for replays",replays);
    if (plan.hold==7) { ImGui::TextWrapped("All three: continuous seat, including unclassified cuts. Return to game camera to stop."); }
    else {
        if (ImGui::Combo("Return to seat",&resume,returns,int(std::size(returns)))) { plan.resume=Return(resume); }
        ImGui::TextWrapped("Uncertain handoffs use the game view. Use a TV pitching camera in the game for automatic returns.");
    }
    if (ImGui::Combo("Custom seat rotation",&rotation,rotations,int(std::size(rotations)))) {
        plan.rotation=Rotation(rotation);
    }
    const auto first=plan.start(favorite);
    bool ready=first<count && available[first];
    if (plan.rotation==Rotation::off) {
        ImGui::Text("Seat: %s",ready ? label(first) : "Set a favorite first");
    } else {
        ImGui::TextWrapped("One slot per inning if advanced manually. Empty slots are skipped. Controller Next/Previous seat follows this list. Automatic advances after 1.25 s away and three verified pitch samples, not by batter or inning.");
        if (ImGui::Button("Load example lineup")) { plan.order={1,1,1,6,6,6,5,5,2}; }
        ready=true;
        unsigned filled{};
        for (unsigned i=0;i<steps;++i) {
            auto& row=plan.order[i];
            ImGui::PushID(int(i));
            ImGui::Text("%u",i+1); ImGui::SameLine();
            if (ImGui::BeginCombo("##rotation",row ? label(row-1) : "Skip")) {
                if (ImGui::Selectable("Skip",!row)) { row=0; }
                for (unsigned j=0;j<count;++j) {
                    if (available[j] && ImGui::Selectable(label(j),row==j+1)) { row=j+1; }
                }
                ImGui::EndCombo();
            }
            if (row) { ++filled; ready=ready && available[row-1]; }
            ImGui::PopID();
        }
        ready=ready && filled;
        if (!ready) { ImGui::TextWrapped("Choose seats for this park or clear missing entries."); }
    }
    if (plan!=previous && plan.valid()) {
        std::scoped_lock guard{stand.edit};
        auto& cfg=stand.setup(legacy,park);
        if (stand.park.load()==park && cfg.plan==previous) { cfg.plan=plan; }
    }
    if (ready && ImGui::Button("Start / restart this program")) { request(Command::program); }
    ImGui::TextWrapped("Edits apply on Start. Save your profile to keep this park's program. Automatic seating is armed per session, never on profile load.");
    ImGui::TreePop();
}

inline void edit_field_seats(Stand& stand, unsigned park, bool legacy) {
    using namespace broadcast;
    const auto request=[&](Command cmd, unsigned id=0) {
        stand.post(cmd,trace::Recorder::clock_ns(),park,id);
    };
    if (stand.active.load() && ImGui::TreeNode("Look toward")) {
        if (ImGui::Button("Home plate")) { request(Command::look,unsigned(Aim::home)); }
        ImGui::SameLine();
        if (ImGui::Button("Pitcher")) { request(Command::look,unsigned(Aim::mound)); }
        if (ImGui::Button("Restore heading")) { request(Command::look,unsigned(Aim::original)); }
        bool calibrated{};
        {
            std::scoped_lock guard{stand.edit};
            calibrated=stand.setup(legacy,park).board.valid;
        }
        if (calibrated && ImGui::Button("Scoreboard heading")) { request(Command::look,unsigned(Aim::board)); }
        ImGui::TextWrapped("Turn the base camera with Fine-tune, not your headset. Save its direction for this park. This is a heading, not tracking a mesh.");
        if (ImGui::Button(calibrated ? "Replace scoreboard heading" : "Save scoreboard heading")) { request(Command::save_board); }
        ImGui::TreePop();
    }
    if (!ImGui::TreeNode("Dugout experience")) { return; }
    static int index{};
    static unsigned confirm=seats::unknown;
    if (ImGui::Combo("Position",&index,dugouts,int(extras))) { confirm=seats::unknown; }
    const unsigned key=(unsigned(legacy)*seats::parks+park)*extras+unsigned(index);
    bool stored{};
    {
        std::scoped_lock guard{stand.edit};
        stored=stand.setup(legacy,park).local[index].valid;
    }
    ImGui::TextWrapped("Pin a dugout cut from Recent, or start from the baseline and adjust in small steps. Check the roof, field and players before storing. Positions are local to this park.");
    if (ImGui::Button("Start from this dugout side")) { request(Command::visit,index<4 ? 2 : 3); }
    if (stored) {
        if (ImGui::Button("Go to calibrated position")) { request(Command::local,index); }
        bool checked=confirm==key;
        if (ImGui::Checkbox("Allow replacing or clearing this position",&checked)) { confirm=checked ? key : seats::unknown; }
    } else { ImGui::TextDisabled("Not calibrated yet"); }
    if (stand.active.load() && (!stored || confirm==key) && ImGui::Button("Store inspected pin here")) {
        request(Command::store_local,index); confirm=seats::unknown;
    }
    if (stored && confirm==key && ImGui::Button("Clear this position")) {
        request(Command::clear_local,index); confirm=seats::unknown;
    }
    ImGui::TreePop();
}
} // namespace uevr::prospi::matchday
