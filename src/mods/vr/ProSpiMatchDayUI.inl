// Included by VR.cpp alongside the other ProSpi controls.
#include "ProSpiParkCardUI.inl"
#include "ProSpiBroadcastUI.inl"
namespace uevr::prospi::matchday {

inline unsigned read_number(const utility::Config& cfg, const std::string& key, unsigned fallback) {
    const auto text = cfg.get(key);
    if (!text) { return fallback; }
    unsigned number{};
    const auto end = text->data() + text->size();
    const auto result = std::from_chars(text->data(),end,number);
    return result.ec == std::errc{} && result.ptr == end ? number : fallback;
}

inline bool export_history(Recorder& recorder) noexcept try {
    const auto history = recorder.copy();
    if (!history || !history->total) { return false; }
    const auto root = profiles::active() / "prospi_matchday";
    std::filesystem::create_directories(root);
    std::ofstream out{root / ("flight-" + profiles::stamp() + ".csv")};
    out.imbue(std::locale::classic());
    out << "event,trigger_ns,sample_ns,frame,tick_ms,x,y,z,pitch,yaw,fov,dolly,lift,aim_valid,depth,aim_y,preset,mode,guard,repair,rig,shadows,crowd_budget,flags,side,paired,eye_offset_delta,pinned,native_frame,aim_x_cm,aim_y_cm,aim_z_cm,"
           "source_valid,source_x,source_y,source_z,source_pitch,source_yaw,preshadows,cull_calls,instances,lods,cot_in,cot_out,slope_in,slope_out,bias_out,player_calls,restored,intentional_off,bookmark,seat_index\n";
    const auto row = [&](uint64_t event, uint64_t trigger, const Sample& s, const char* bookmark = "") {
        out << event << ',' << trigger << ',' << s.ns << ',' << s.frame << ',' << s.ms << ','
            << s.x << ',' << s.y << ',' << s.z << ',' << s.pitch << ',' << s.yaw << ',' << s.fov << ','
            << s.dolly << ',' << s.lift << ',' << s.target << ',' << s.depth << ',' << s.target_y << ','
            << s.preset << ',' << s.mode << ',' << s.guard << ',' << s.repair << ',' << s.rig << ','
            << s.shadows << ',' << s.relief << ',' << s.flags << ',' << s.right << ',' << s.paired << ','
            << s.eye_delta << ',' << s.pinned << ',' << s.native_frame << ',' << s.aim[0] << ',' << s.aim[1] << ',' << s.aim[2] << ','
            << s.source_valid << ',' << s.source_pos[0] << ',' << s.source_pos[1] << ',' << s.source_pos[2] << ','
            << s.source_rot[0] << ',' << s.source_rot[1] << ',' << s.preshadows << ',' << s.cull_calls << ','
            << s.instances << ',' << s.lods << ',' << s.cot_in << ',' << s.cot_out << ',' << s.slope_in << ','
            << s.slope_out << ',' << s.bias_out << ',' << s.player_calls << ',' << s.restored << ',' << s.intentional_off
            << ',' << bookmark << ',' << s.seat_index << '\n';
    };
    const auto& h = *history;
    for (auto i = h.triggers - (std::min)(h.triggers,uint64_t(History::count)); i < h.triggers; ++i) {
        const auto& event = h.events[i % History::count];
        for (unsigned j = 0; j < event.size; ++j) { row(i+1,event.trigger,event.context[j]); }
    }
    for (auto i = h.total - (std::min)(h.total,uint64_t(History::capacity)); i < h.total; ++i) {
        row(0,0,h.ring[i % History::capacity]);
    }
    for (auto i=h.marked-(std::min)(h.marked,unsigned(h.bookmarks.size())); i<h.marked; ++i) {
        const auto& m=h.bookmarks[i%h.bookmarks.size()];
        for (unsigned j=m.size; j; --j) { row(h.triggers+i+1,m.trigger,m.context[j-1],marks[unsigned(m.category)]); }
    }
    out.close();
    return bool(out);
} catch (...) { return false; }

inline bool start_report(State& state) noexcept try {
    if (state.report.valid()) { return false; }
    auto data = state.recorder.scores();
    if (data.rows.empty()) { return false; }
    auto root = profiles::active() / "prospi_matchday";
    state.report = std::async(std::launch::async,[root,data=std::move(data)]() noexcept {
        try {
            std::filesystem::create_directories(root);
            std::ofstream out{root / ("scorecard-" + profiles::stamp() + ".csv")};
            out.imbue(std::locale::classic());
            write_scores(out,data,cut);
            out.close();
            return bool(out);
        } catch (...) { return false; }
    });
    return true;
} catch (...) { return false; }

inline void toggle(const char* label, std::atomic<bool>& option) {
    bool value = option.load();
    if (ImGui::Checkbox(label,&value)) { option.store(value); }
}

// Exchange Match Day options, not executable addresses, display settings,
// controller bindings or live seat coordinates. Bound both name and file size.
template<class Transfer>
bool exchange_preset(const char* name, bool write, Transfer transfer) noexcept try {
    const std::string_view label{name};
    if (label.empty() || label.size() > 32 ||
        label.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") != label.npos) { return false; }
    const auto folder = profiles::active() / "prospi_matchday";
    const auto file = folder / ("settings-" + std::string(label) + ".txt");
    utility::Config cfg{};
    if (write) {
        std::filesystem::create_directories(folder);
        if (std::filesystem::exists(file)) { return false; }
        cfg.set<unsigned>("MatchDayVersion",1);
        transfer(cfg);
        return cfg.save(file.string());
    }
    if (!std::filesystem::is_regular_file(file) || std::filesystem::file_size(file) > 32768 ||
        !cfg.load(file.string()) || read_number(cfg,"MatchDayVersion",0) != 1 ||
        read_number(cfg,"VR_ProSpiMatchDayGain",101) > 100) { return false; }
    for (const auto key : {"VR_ProSpiMatchDayEase","VR_ProSpiMatchDayHaptics","VR_ProSpiMatchDayCrowd","VR_ProSpiMatchDayTV"}) {
        if (!cfg.get<bool>(key).has_value()) { return false; }
    }
    for (unsigned i = 0; i < slots; ++i) {
        const auto key = "VR_ProSpiTVTrim_" + std::to_string(i);
        if (cfg.get(key) && !decode_row(i,read_number(cfg,key,0))) { return false; }
    }
    transfer(cfg);
    return true;
} catch (...) { return false; }

inline void edit_focus(player_focus::Distances& settings) {
    const auto slider = [](const char* label, std::atomic<unsigned>& target, unsigned initial) {
        float meters = initial * 0.1f;
        if (ImGui::SliderFloat(label, &meters, 3.0f, 10.0f, "%.1f m") && std::isfinite(meters)) {
            target.store(unsigned(std::lround(std::clamp(meters, 3.0f, 10.0f) * 10)));
        }
    };
    slider("Player Focus distance", settings.common, settings.get(parks));
    ImGui::TextWrapped("Defensive Player Focus orbit only. Trigger / Life zoom stays manual. Default: 5.5 m.");
    const auto park = settings.last_park.load(std::memory_order_relaxed);
    if (park >= parks) { ImGui::TextDisabled("Park options unlock on a verified Player Focus orbit."); return; }
    ImGui::PushID(int(park));
    auto& row = settings.overrides[park];
    bool custom = player_focus::valid_dm(row.load());
    ImGui::Text("Last verified park: %u", park);
    ImGui::SameLine();
    if (ImGui::Checkbox("Override distance here", &custom)) {
        row.store(custom ? settings.get(parks) : 0u);
    }
    if (custom) { slider("This park's distance", row, settings.get(park)); }
    ImGui::PopID();
}

inline void edit_tv(State& state, tv::Tunings legacy) {
    static int park = parks, view = 0;
    static bool batting = false;
    constexpr const char* names[]{"By Ballpark", "Close (#5)", "Normal (#6)", "Overhead (#7)", "Side (#8)"};
    static_assert(std::size(names) == views);
    const auto live = state.current_slot.load();
    if (live < slots) {
        if (ImGui::Button("Edit detected TV view")) {
            park = live / (views*2); view = live % views; batting = (live / views) % 2;
        }
        ImGui::Text("Last verified: park %u, %s, %s",live / (views*2),names[live%views],
            (live / views) % 2 ? "batting" : "pitching");
    } else { ImGui::TextDisabled("No verified TV mount"); }
    if (ImGui::Button("All parks")) { park = parks; }
    ImGui::SliderInt("Stadium ID",&park,0,parks,park == parks ? "All parks" : "%d");
    ImGui::Combo("TV rig",&view,names,views);
    ImGui::Checkbox("Batting (direct TV owner only)",&batting);
    park = std::clamp(park,0,int(parks)); view = std::clamp(view,0,int(views)-1);
    const auto id = (park*2 + int(batting))*views + view;
    auto& row = state.trims.rows[id];
    auto previous = decode_row(id,row.load());
    const auto base = !batting && view == 0 ? legacy.ballpark : !batting && view == 3 ? legacy.overhead : tv::Tuning{};
    auto trim = previous.value_or(Trim{base.dolly_cm,base.fov_percent});
    if (!previous && park != parks) {
        const auto inherited=(parks*2+int(batting))*views+view;
        trim = decode_row(inherited,state.trims.rows[inherited].load()).value_or(trim);
    }
    ImGui::PushID(int(id));
    bool changed = ImGui::SliderInt("Dolly (cm)", &trim.dolly,tv::dolly_min_cm,row_max(id));
    if (row_max(id) > tv::dolly_max_cm) {
        ImGui::TextWrapped("For a closer high pitching view, move Dolly past +1600. The combined travel stops 10 m before the aim point.");
    }
    changed |= ImGui::SliderInt("Framing FOV (%)", &trim.fov,tv::fov_min_percent,tv::fov_max_percent);
    changed |= ImGui::SliderInt("Lift (cm)", &trim.height,-30,30);
    changed |= ImGui::SliderInt("Side (cm)", &trim.side,-30,30);
    if (changed && valid(trim) && trim.dolly <= row_max(id)) { row.store(encode(trim)); }
    if (previous) {
        if (ImGui::Button("Clear this override")) { row.store(0); }
    } else { ImGui::TextDisabled("Inherited until edited"); }
    ImGui::PopID();
    ImGui::TextWrapped("Park overrides win over All parks. FOV changes subject size using dolly, not headset optics. Small offsets have floor limits, not collision detection. No replay or behind-plate overrides.");
}
inline void edit_shortcuts(Shortcuts& pad) {
    constexpr const char* modifiers[]{"Off","Back","Left stick click","Right stick click"};
    constexpr const char* buttons[]{"Unbound","Up","Down","Left","Right","A","B","X","Y","LB","RB"};
    constexpr const char* actions[]{"Next seat","Previous seat","Return to broadcast","Favorite","Pin","Seated recenter","Mark last shot"};
    static_assert(std::size(actions)==Shortcuts::count && std::size(buttons)==std::size(Shortcuts::keys));
    auto value=pad.bindings.load();
    int mod=int(value>>28);
    ImGui::TextWrapped("Physical XInput controller 1. Hold the modifier and tap a button. Inputs still reach the game. Seated recenter changes UEVR yaw and standing height, only while pinned.");
    if (ImGui::Combo("Modifier",&mod,modifiers,4)) {
        value=(value&0x0fffffff)|(unsigned(mod)<<28); pad.configure(value);
    }
    for (unsigned i=0;i<Shortcuts::count;++i) {
        int key=int(Shortcuts::button(value,i));
        if (ImGui::Combo(actions[i],&key,buttons,int(std::size(buttons)))) {
            // Rebinding moves the old assignment, never fires two actions.
            for (unsigned j=0;j<Shortcuts::count;++j) {
                if (i==j || Shortcuts::button(value,j)==unsigned(key)) { value&=~(15u<<(4*j)); }
            }
            value|=unsigned(key)<<(4*i);
            pad.configure(value);
        }
    }
}
inline void edit_seats(Stand& stand, bool legacy) {
    static int selected{};
    static seats::Trim trim{};
    static unsigned last_park = seats::unknown;
    static bool confirm{};
    const auto park = stand.park.load();
    if (park != last_park) { last_park = park; trim = {}; confirm = false; }
    const auto request = [&](Command action) {
        stand.post(action,trace::Recorder::clock_ns(),park,unsigned(selected),trim);
        confirm = false;
    };
    if (legacy) { ImGui::TextDisabled("ProSpi 2025: separate stadium seats and favorites. No TV trims."); }
    if (ImGui::Button("Detect stadium")) { request(Command::detect); }
    if (!stand.active.load() && stand.mode.load()==Mode::manual) {
        if (ImGui::Button("Season Ticket at next verified TV pitch")) { stand.armed.store(Mode::season); }
        if (ImGui::Button("Director at next verified TV pitch")) { stand.armed.store(Mode::director); }
        if (ImGui::Button("Auto-seat with this park's program at next TV pitch")) { stand.armed.store(Mode::smart); }
        if (stand.armed.load()!=Mode::manual) { ImGui::TextDisabled("Armed for the next verified TV pitch"); }
    }
    ImGui::TextWrapped("Season Ticket holds your favorite throughout a CPU exhibition. Director uses it only during verified live TV pitching. All other views stay with the game and Mode 3. Return to game camera cancels either.");
    edit_recent(stand,park);
    if (park < tv::park_count(legacy)) {
        ImGui::Text("Last verified park: %u",park);
        edit_director(stand,park,legacy);
        edit_field_seats(stand,park,legacy);
        if (ImGui::Combo("Seat",&selected,seats::names,int(seats::count))) { confirm = false; }
        selected = std::clamp(selected,0,int(seats::count)-1);
        bool custom{};
        unsigned favorite{};
        {
            std::scoped_lock guard{stand.edit};
            auto& lib=stand.library(legacy);
            custom = lib.book.rows[park][selected].valid;
            favorite = lib.favorite(park);
        }
        if (favorite<seats::count) {
            ImGui::Text("Favorite: %s",seats::names[favorite]);
            if (ImGui::Button("Use Season Ticket")) { request(Command::ticket); }
            if (ImGui::Button("Start Broadcast Director")) { request(Command::direct); }
        }
        const bool preset = unsigned(selected) < seats::presets;
        if (preset || custom) {
            if (ImGui::Button(favorite==unsigned(selected) ? "Remove favorite" : "Make favorite here")) {
                std::scoped_lock guard{stand.edit};
                auto& lib=stand.library(legacy);
                if (lib.lookup(park,selected,legacy).valid) {
                    lib.favorites[park]=favorite==unsigned(selected) ? 0 : unsigned(selected)+1;
                }
            }
            if (ImGui::Button(custom ? "Use saved seat" : "Use starting view")) { request(Command::visit); trim = {}; }
        } else { ImGui::TextDisabled("Empty slot. Pin or adjust a view first."); }
        if (stand.active.load()) {
            if (ImGui::TreeNode("Fine-tune pinned view")) {
                ImGui::TextWrapped("Relative to the last pin or selected seat. Nothing moves until Apply.");
                ImGui::SliderInt("Forward (cm)##seat",&trim.forward,-200,200);
                ImGui::SliderInt("Right (cm)##seat",&trim.side,-150,150);
                ImGui::SliderInt("Height (cm)##seat",&trim.height,-100,150);
                ImGui::SliderInt("Turn (degrees)##seat",&trim.yaw,-30,30);
                ImGui::SliderInt("Pitch (degrees)##seat",&trim.pitch,-20,20);
                if (ImGui::Button("Apply adjustment")) { request(Command::adjust); }
                ImGui::SameLine();
                if (ImGui::Button("Reset adjustment")) { trim = {}; request(Command::adjust); }
                if (ImGui::Button("Use current pin as adjustment origin")) { request(Command::rebase); trim={}; }
                ImGui::TreePop();
            }
        }
        if (custom) { ImGui::Checkbox("Allow replacing or clearing this saved seat",&confirm); }
        if (stand.active.load() && (!custom || confirm)) {
            if (ImGui::Button("Store pinned view in selected slot")) { request(Command::store); }
        }
        if (custom && confirm && ImGui::Button(preset ? "Restore starting view in slot" : "Clear saved slot")) {
            request(Command::clear);
        }
        ImGui::TextWrapped("Save your UEVR profile to keep edited slots. Seats never activate on startup. Starting views are camera positions, not collision-tested stadium seats.");
    } else if (!legacy) { ImGui::TextDisabled("Detect on a steady shot to unlock this park's seats."); }
    switch (stand.feedback.load()) {
    case Feedback::retry: ImGui::TextWrapped("Camera changed. Retry on a steady shot."); break;
    case Feedback::unavailable: ImGui::TextWrapped("No verified park or usable pin. Try a steady field view."); break;
    case Feedback::changed: ImGui::TextWrapped("Park changed. Check the new selection and retry."); break;
    case Feedback::empty: ImGui::TextDisabled("No saved pose here."); break;
    case Feedback::invalid: ImGui::TextWrapped("Position or tilt outside limits. Seat unchanged."); break;
    case Feedback::stored: ImGui::TextDisabled("Seat stored. Save your profile to persist."); break;
    case Feedback::cleared: ImGui::TextDisabled("Saved pose removed. Current view unchanged."); break;
    case Feedback::applied: ImGui::TextDisabled("Seat applied."); break;
    default: break;
    }
}
} // namespace uevr::prospi::matchday

void VR::load_prospi_matchday(const utility::Config& cfg, bool defaults, bool preset) {
    namespace day = uevr::prospi::matchday;
    auto& md = m_matchday;
    // Both editions may share a config. Retain dormant eBaseball values on
    // 2025 saves; actual camera and budget eligibility is edition gated.
    if (!preset) {
        std::scoped_lock guard{md.stand.edit};
        for (bool legacy : {false,true}) {
            auto& lib=md.stand.library(legacy);
            lib={};
            for (unsigned p=0;p<day::tv::park_count(legacy);++p) {
                auto& settings=md.stand.setup(legacy,p);
                if (defaults) { settings={}; }
                else { settings.load(cfg,day::broadcast::key(legacy,p)); }
            }
            if (defaults) { continue; }
            lib.book.load(cfg,legacy ? "VR_ProSpi2025SeatV1_" : day::seats::Book::prefix);
            for (unsigned p=0;p<day::parks;++p) {
                const auto index=day::read_number(cfg,(legacy?"VR_ProSpi2025Favorite_":"VR_ProSpiFavorite_")+std::to_string(p),0);
                if (index && lib.lookup(p,index-1,legacy).valid) { lib.favorites[p]=index; }
            }
        }
        md.shortcuts.configure(defaults ? 0 : day::read_number(cfg,"VR_ProSpiSeatShortcuts",0));
        md.comfort.vertical.store(!defaults && cfg.get<bool>("VR_ProSpiEaseVertical").value_or(false));
        md.comfort.turn.store(!defaults && cfg.get<bool>("VR_ProSpiEaseTurn").value_or(false));
        md.comfort.dim.store(!defaults && cfg.get<bool>("VR_ProSpiSeatDim").value_or(false));
        md.roof_check.store(!defaults && cfg.get<bool>("VR_ProSpiStadiumSingleCheck").value_or(false));
        namespace pf = uevr::prospi::player_focus;
        const auto dm = defaults ? pf::default_dm : day::read_number(cfg,"VR_ProSpiPlayerFocusDm",pf::default_dm);
        md.focus.common.store(pf::valid_dm(dm) ? dm : pf::default_dm);
        for (unsigned p=0; p<pf::parks; ++p) {
            const auto value = defaults ? 0u : day::read_number(cfg,"VR_ProSpiPlayerFocusParkDm_"+std::to_string(p),0);
            md.focus.overrides[p].store(pf::valid_dm(value) ? value : 0u);
        }
        md.preserve_plate.store(!defaults && cfg.get<bool>("VR_ProSpiSeatPreservePlate").value_or(false));
    }
    md.ease.store(!defaults && cfg.get<bool>("VR_ProSpiMatchDayEase").value_or(false));
    md.crowd.store(!defaults && cfg.get<bool>("VR_ProSpiMatchDayCrowd").value_or(false));
    md.extra_shadows.store(!defaults && cfg.get<bool>("VR_ProSpiMatchDayShadowCoverage").value_or(false));
    md.preshadows.store(!defaults && cfg.get<bool>("VR_ProSpiMatchDayPreshadows").value_or(false));
    md.haptics.store(!defaults && cfg.get<bool>("VR_ProSpiMatchDayHaptics").value_or(false));
    md.strength.store(defaults ? 65 : int((std::min)(100u,day::read_number(cfg,"VR_ProSpiMatchDayGain",65))));
    for (unsigned i = 0; i < day::slots; ++i) {
        const auto value = defaults ? 0u : day::read_number(cfg,"VR_ProSpiTVTrim_" + std::to_string(i),0);
        md.trims.rows[i].store(day::decode_row(i,value) ? value : 0);
    }
    md.extended.store(!defaults && cfg.get<bool>("VR_ProSpiMatchDayTV").value_or(false));
    if (!preset && (md.stand.recording.load() || md.stand.mode.load()==day::Mode::smart ||
        md.stand.armed.load()==day::Mode::smart)) {
        md.stand.command.store(day::Command::reset);
    } else if (defaults) {
        md.stand.command.store(day::Command::release);
    }
    if (defaults) {
        md.recorder.enable(false);
    }
}
void VR::save_prospi_matchday(utility::Config& cfg, bool preset) {
    namespace day=uevr::prospi::matchday;
    auto& md = m_matchday;
    if (!preset) {
        std::scoped_lock guard{md.stand.edit};
        for (bool legacy : {false,true}) {
            auto& lib=md.stand.library(legacy);
            lib.book.save(cfg,legacy ? "VR_ProSpi2025SeatV1_" : day::seats::Book::prefix);
            for (unsigned p=0;p<day::tv::park_count(legacy);++p) {
                md.stand.setup(legacy,p).save(cfg,day::broadcast::key(legacy,p));
            }
            for (unsigned p=0;p<day::parks;++p) {
                if (lib.favorites[p]) {
                    cfg.set<unsigned>((legacy?"VR_ProSpi2025Favorite_":"VR_ProSpiFavorite_")+std::to_string(p),lib.favorites[p]);
                }
            }
        }
        cfg.set<unsigned>("VR_ProSpiSeatShortcuts",md.shortcuts.bindings.load());
        cfg.set<bool>("VR_ProSpiEaseVertical",md.comfort.vertical.load());
        cfg.set<bool>("VR_ProSpiEaseTurn",md.comfort.turn.load());
        cfg.set<bool>("VR_ProSpiSeatDim",md.comfort.dim.load());
        cfg.set<bool>("VR_ProSpiStadiumSingleCheck",md.roof_check.load());
        cfg.set<unsigned>("VR_ProSpiPlayerFocusDm",md.focus.common.load());
        for (unsigned p=0; p<day::parks; ++p) {
            if (const auto dm = md.focus.overrides[p].load()) {
                cfg.set<unsigned>("VR_ProSpiPlayerFocusParkDm_"+std::to_string(p),dm);
            }
        }
        cfg.set<bool>("VR_ProSpiSeatPreservePlate",md.preserve_plate.load());
    }
    cfg.set<bool>("VR_ProSpiMatchDayHaptics",md.haptics.load());
    cfg.set<int>("VR_ProSpiMatchDayGain",md.strength.load());
    cfg.set<bool>("VR_ProSpiMatchDayEase",md.ease.load());
    cfg.set<bool>("VR_ProSpiMatchDayCrowd",md.crowd.load());
    cfg.set<bool>("VR_ProSpiMatchDayShadowCoverage",md.extra_shadows.load());
    cfg.set<bool>("VR_ProSpiMatchDayPreshadows",md.preshadows.load());
    cfg.set<bool>("VR_ProSpiMatchDayTV",md.extended.load());
    for (unsigned i = 0; i < uevr::prospi::matchday::slots; ++i) {
        if (auto packed = md.trims.rows[i].load()) {
            cfg.set<unsigned>("VR_ProSpiTVTrim_" + std::to_string(i),unsigned(packed));
        }
    }
}

void VR::draw_prospi_matchday() {
    namespace day = uevr::prospi::matchday;
    namespace profiles = uevr::prospi::profiles;
    auto& md = m_matchday;
    const bool baseball = is_ebaseball_pro_spirit_variant();
    ImGui::PushID("matchday");
    draw_native_rhi_command_page_checks();
    day::toggle("Single stadium observation per setter (Experimental)",md.roof_check);
    ImGui::TextWrapped("Stadium: reuse only the component check within one roof callback. No visibility rules change.");
    ImGui::TextWrapped("Camera tools require Mode 3 and the automatic camera. Match Day does not switch rendering modes.");
    if (baseball) {
        day::edit_focus(md.focus);
        struct Options { bool ease, haptics, crowd, shadows; };
        static std::optional<Options> custom;
        const auto apply = [&](Options v) {
            if (!custom) { custom = Options{md.ease.load(),md.haptics.load(),md.crowd.load(),m_prospi_slow_shot_shadows->value()}; }
            md.ease.store(v.ease); md.haptics.store(v.haptics); md.crowd.store(v.crowd);
            m_prospi_slow_shot_shadows->value() = v.shadows;
        };
        if (ImGui::TreeNode("Quick presets")) {
            ImGui::TextWrapped("Broadcast: original corrections. Comfort: ease recovery. Immersive: ease + short haptics. Performance: ease + adaptive crowd and shadow relief. TV placement, players and headset settings stay unchanged.");
            const bool shadows = custom ? custom->shadows : m_prospi_slow_shot_shadows->value();
            if (ImGui::Button("Broadcast")) { apply({false,false,false,shadows}); }
            ImGui::SameLine();
            if (ImGui::Button("Comfort")) { apply({true,false,false,shadows}); }
            if (ImGui::Button("Immersive")) { apply({true,true,false,shadows}); }
            ImGui::SameLine();
            if (ImGui::Button("Performance")) { apply({true,false,true,true}); }
            if (custom && ImGui::Button("Restore custom (this session)")) { apply(*custom); custom.reset(); }
            ImGui::TreePop();
        }
        day::toggle("Ease continuous Mode 3 corrections",md.ease);
        day::toggle("Extended slow-shot shadows (Experimental)",md.extra_shadows);
        day::toggle("Small preshadow relief (Experimental)",md.preshadows);
        if (md.extra_shadows.load() || md.preshadows.load()) {
            if (!m_prospi_slow_shot_shadows->value()) {
                ImGui::TextDisabled("Requires Slow Shot Shadow Relief.");
                if (ImGui::Button("Enable Slow Shot Shadow Relief")) { m_prospi_slow_shot_shadows->value() = true; }
            }
            ImGui::TextWrapped("Extended: include verified plate and side pans, even from a pinned seat. Preshadows: fade small shadows sooner only if slow frames persist. Neither option hides players or spectators.");
        }
        using Pre = uevr::prospi::slow_shots::Status;
        const auto pre = md.pre_status.load(std::memory_order_relaxed);
        if (pre == Pre::active) { ImGui::TextUnformatted("Small preshadow relief active"); }
        if (pre == Pre::restore_pending) { ImGui::TextUnformatted("Preshadow restore pending"); }
        if (pre == Pre::declined) { ImGui::TextDisabled("Preshadow settings unavailable or customized; skipped"); }
        day::toggle("Adaptive crowd LOD (Experimental)",md.crowd);
        if (md.crowd.load()) {
            ImGui::TextWrapped("Reduces only an existing Spectator World LOD boost during sustained slow shots. Budget: %s",
                md.relief.load() ? "requested" : "idle");
        }
        day::toggle("Per-stadium TV placement (Experimental)",md.extended);
        if (md.extended.load()) {
            if (!m_prospi_tv_pitching_placement->value()) {
                if (ImGui::Button("Enable required TV Pitching Placement")) { m_prospi_tv_pitching_placement->value() = true; }
            }
            day::edit_tv(md,{m_prospi_tv_ballpark_tuning.load(),m_prospi_tv_overhead_tuning.load()});
        }
    }
    day::toggle("Short game rumble on VR controllers",md.haptics);
    if (md.haptics.load()) {
        int value = md.strength.load();
        if (ImGui::SliderInt("Rumble intensity (%)",&value,0,100)) { md.strength.store(std::clamp(value,0,100)); }
    }
    if (ImGui::TreeNode("Spectator seat (Experimental)")) {
        ImGui::TextWrapped("For CPU exhibitions only. Pins the game camera, not head tracking. Travel or loss of camera ownership releases the seat.");
        if (baseball) {
            day::toggle("Keep catcher and plate umpire visible (Experimental)",md.preserve_plate);
            if (md.preserve_plate.load()) {
                ImGui::TextWrapped("Pinned seats only. Requires Balanced player preservation and the game's standard behind-plate pitch view. Field-level and close seats are excluded.");
                if (m_prospi_player_visibility_mode.load() != uint8_t(ProSpiPlayerVisibilityMode::BALANCED)) {
                    ImGui::TextDisabled("Waiting for Balanced player preservation.");
                } else if (!m_prospi_player_native_ready.load(std::memory_order_acquire) || !md.plate_supported) {
                    ImGui::TextDisabled("Plate player layout not verified.");
                } else {
                    ImGui::TextDisabled("Session restores: catcher %llu / plate umpire %llu",
                        (unsigned long long)md.plate_restores[0].load(), (unsigned long long)md.plate_restores[1].load());
                }
            }
        }
        const auto edition = m_prospi_subject_edition.load();
        if (!edition) { m_prospi_subject_validate_requested.store(true); }
        if (edition > 0 && uses_prospi_camera_cut_guard()) {
            if (ImGui::Button("Pin this view")) { md.stand.post(day::Command::pin,uevr::prospi::trace::Recorder::clock_ns()); }
            if (md.stand.saved.load() && ImGui::Button("Recall seat")) { md.stand.post(day::Command::recall,uevr::prospi::trace::Recorder::clock_ns()); }
        } else { ImGui::TextDisabled("Waiting for a supported automatic Mode 3 camera"); }
        if (ImGui::Button("Return to game camera")) { md.stand.command.store(day::Command::release); }
        ImGui::TextDisabled("%s%s",md.stand.mode.load()==day::Mode::director ? "Director: " :
            md.stand.mode.load()==day::Mode::season ? "Season Ticket: " : "",md.stand.active.load() ? "Pinned" : "Game camera");
        const bool legacy=edition==int(uevr::prospi::subject::Edition::prospi2025);
        if ((legacy || (baseball && edition == int(uevr::prospi::subject::Edition::ebaseball))) && uses_prospi_camera_cut_guard()) {
            day::edit_seats(md.stand,legacy);
            day::edit_card(md,legacy);
        }
        ImGui::TreePop();
    }
    if (ImGui::TreeNode("Controller shortcuts")) {
        day::edit_shortcuts(md.shortcuts);
        ImGui::TreePop();
    }
    if (ImGui::TreeNode("Camera comfort (Experimental)")) {
        day::toggle("Soften vertical jolts in cinematic pans",md.comfort.vertical);
        day::toggle("Soften fast cinematic turns",md.comfort.turn);
        ImGui::TextWrapped("Continuous authored pans only. No smoothing on cuts, safety pullbacks, ball follow or headset motion.");
        day::toggle("Briefly dim large seat moves (OpenXR)",md.comfort.dim);
        if (md.comfort.dim.load()) {
            ImGui::TextWrapped(get_openxr_runtime() && get_openxr_runtime()->prospi_seat_dim ?
                "Projection dimming available. HUD unaffected." :
                "Inactive. Save and restart with a runtime supporting XR_KHR_composition_layer_color_scale_bias.");
        }
        ImGui::TreePop();
    }
    static const char* status = "";
    if (md.report.valid() && md.report.wait_for(std::chrono::seconds{0}) == std::future_status::ready) {
        status = md.report.get() ? "Scorecard saved in prospi_matchday." : "Scorecard write failed.";
    }
    bool on = md.recorder.enabled.load();
    if (ImGui::Checkbox("Record Mode 3 incidents (session only)",&on)) {
        md.recorder.enable(on);
        if (!on) { status = day::start_report(md) ? "Preparing scorecard..." : "No data or report already running."; }
    }
    if (baseball && on) { ImGui::TextWrapped("Sustained drops mark the log. Run capture-prospi.ps1 separately for CPU/GPU traces."); }
    ImGui::Text("Saved windows: %u / %u, plus last %u samples",md.recorder.retained.load(),day::History::count,day::History::capacity);
    if (on || md.recorder.marked.load()) {
        static int category{};
        ImGui::Combo("Last shot",&category,day::marks,int(std::size(day::marks)));
        if (ImGui::Button("Mark last 5 seconds")) {
            status = md.recorder.mark(day::Mark(category)) ? "Marked. Export flight CSV to keep." : "No samples.";
        }
        ImGui::SameLine(); ImGui::Text("%u / 12 retained",md.recorder.marked.load());
    }
    ImGui::TextWrapped("Stop recording to save a scorecard (last 216,000 engine ticks; not headset FPS). Compare like shots; timing does not prove cause. Automatic labels are estimates.");
    if (!md.report.valid() && ImGui::Button("Save scorecard now")) {
        status = day::start_report(md) ? "Preparing scorecard..." : "No samples or report unavailable.";
    }
    if (ImGui::Button("Export flight CSV")) {
        status = day::export_history(md.recorder) ? "Saved in prospi_matchday." : "No samples or export failed.";
    }
    ImGui::SameLine();
    if (ImGui::Button("Clear recording")) { md.recorder.clear(); status = ""; }
    if (ImGui::TreeNode("Share Match Day settings")) {
        static char name[33] = "Custom";
        ImGui::InputText("Set name",name,sizeof(name));
        ImGui::TextWrapped("Letters, numbers, - and _ only. Exports TV offsets and Match Day switches, not your whole profile. Import applies immediately. Use Save Config to keep it.");
        if (ImGui::Button("Export new set")) {
            status = day::exchange_preset(name,true,[&](auto& cfg) { save_prospi_matchday(cfg,true); })
                ? "Saved in prospi_matchday." : "Check name, existing file or folder permissions.";
        }
        ImGui::SameLine();
        if (ImGui::Button("Load set")) {
            status = day::exchange_preset(name,false,[&](auto& cfg) { load_prospi_matchday(cfg,false,true); })
                ? "Match Day set applied." : "Set missing or invalid.";
        }
        ImGui::TreePop();
    }
    if (profiles::current() != profiles::Edition::unknown && ImGui::TreeNode("Edition profiles")) {
        const auto root = Framework::get_persistent_dir();
        if (root == profiles::active()) {
            ImGui::TextWrapped("Shared profile. Split copies the four saved settings/camera files into separate eBaseball and 2025 folders. Save first. Takes effect on next launch. Launcher edits to the shared profile will no longer apply.");
            if (ImGui::Button("Create separate profiles")) {
                status = profiles::stage(root) ? "Profiles staged. Restart the game." : "Not copied. Check for existing folders or missing config.";
            }
        } else { ImGui::TextWrapped("Using separate edition files. Rename prospi_editions/enabled to return to shared settings on next launch."); }
        if (ImGui::Button("Back up saved settings")) {
            const auto& from = profiles::active();
            status = profiles::snapshot(from,from/"saved_sets"/profiles::stamp()) ? "Saved in saved_sets." : "Backup failed.";
        }
        ImGui::TreePop();
    }
    if (*status) { ImGui::TextWrapped("%s",status); }
    ImGui::PopID();
}
