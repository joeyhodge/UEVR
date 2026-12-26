// Included by VR.cpp alongside the other ProSpi controls.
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
           "source_valid,source_x,source_y,source_z,source_pitch,source_yaw,preshadows,cull_calls,instances,lods,cot_in,cot_out,slope_in,slope_out,bias_out,player_calls,restored,intentional_off\n";
    const auto row = [&](uint64_t event, uint64_t trigger, const Sample& s) {
        out << event << ',' << trigger << ',' << s.ns << ',' << s.frame << ',' << s.ms << ','
            << s.x << ',' << s.y << ',' << s.z << ',' << s.pitch << ',' << s.yaw << ',' << s.fov << ','
            << s.dolly << ',' << s.lift << ',' << s.target << ',' << s.depth << ',' << s.target_y << ','
            << s.preset << ',' << s.mode << ',' << s.guard << ',' << s.repair << ',' << s.rig << ','
            << s.shadows << ',' << s.relief << ',' << s.flags << ',' << s.right << ',' << s.paired << ','
            << s.eye_delta << ',' << s.pinned << ',' << s.native_frame << ',' << s.aim[0] << ',' << s.aim[1] << ',' << s.aim[2] << ','
            << s.source_valid << ',' << s.source_pos[0] << ',' << s.source_pos[1] << ',' << s.source_pos[2] << ','
            << s.source_rot[0] << ',' << s.source_rot[1] << ',' << s.preshadows << ',' << s.cull_calls << ','
            << s.instances << ',' << s.lods << ',' << s.cot_in << ',' << s.cot_out << ',' << s.slope_in << ','
            << s.slope_out << ',' << s.bias_out << ',' << s.player_calls << ',' << s.restored << ',' << s.intentional_off << '\n';
    };
    const auto& h = *history;
    for (auto i = h.triggers - (std::min)(h.triggers,uint64_t(History::count)); i < h.triggers; ++i) {
        const auto& event = h.events[i % History::count];
        for (unsigned j = 0; j < event.size; ++j) { row(i+1,event.trigger,event.context[j]); }
    }
    for (auto i = h.total - (std::min)(h.total,uint64_t(History::capacity)); i < h.total; ++i) {
        row(0,0,h.ring[i % History::capacity]);
    }
    out.close();
    return bool(out);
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
        if (cfg.get(key) && !decode(read_number(cfg,key,0))) { return false; }
    }
    transfer(cfg);
    return true;
} catch (...) { return false; }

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
    auto previous = decode(row.load());
    const auto base = !batting && view == 0 ? legacy.ballpark : !batting && view == 3 ? legacy.overhead : tv::Tuning{};
    auto trim = previous.value_or(Trim{base.dolly_cm,base.fov_percent});
    if (!previous && park != parks) {
        trim = decode(state.trims.rows[(parks*2+int(batting))*views+view].load()).value_or(trim);
    }
    ImGui::PushID(int(id));
    bool changed = ImGui::SliderInt("Dolly (cm)", &trim.dolly,tv::dolly_min_cm,tv::dolly_max_cm);
    changed |= ImGui::SliderInt("Framing FOV (%)", &trim.fov,tv::fov_min_percent,tv::fov_max_percent);
    changed |= ImGui::SliderInt("Lift (cm)", &trim.height,-30,30);
    changed |= ImGui::SliderInt("Side (cm)", &trim.side,-30,30);
    if (changed && valid(trim)) { row.store(encode(trim)); }
    if (previous) {
        if (ImGui::Button("Clear this override")) { row.store(0); }
    } else { ImGui::TextDisabled("Inherited until edited"); }
    ImGui::PopID();
    ImGui::TextWrapped("Park overrides win over All parks. FOV changes subject size using dolly, not headset optics. Small offsets have floor limits, not collision detection. No replay or behind-plate overrides.");
}
inline void edit_seats(Stand& stand) {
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
    if (ImGui::Button("Detect stadium")) { request(Command::detect); }
    if (park < seats::parks) {
        ImGui::SameLine(); ImGui::Text("Last verified park: %u",park);
        if (ImGui::Combo("Seat",&selected,seats::names,int(seats::count))) { confirm = false; }
        selected = std::clamp(selected,0,int(seats::count)-1);
        bool custom{};
        {
            std::scoped_lock guard{stand.edit};
            custom = stand.book.rows[park][selected].valid;
        }
        const bool preset = unsigned(selected) < seats::presets;
        if (preset || custom) {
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
    } else { ImGui::TextDisabled("Detect on a steady shot to unlock this park's seats."); }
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

void VR::load_prospi_matchday(const utility::Config& cfg, bool defaults) {
    namespace day = uevr::prospi::matchday;
    auto& md = m_matchday;
    // Both editions may share a config. Retain dormant eBaseball values on
    // 2025 saves; actual camera and budget eligibility is edition gated.
    {
        std::scoped_lock guard{md.stand.edit};
        if (defaults) { md.stand.book = {}; }
        else { md.stand.book.load(cfg); }
    }
    md.ease.store(!defaults && cfg.get<bool>("VR_ProSpiMatchDayEase").value_or(false));
    md.crowd.store(!defaults && cfg.get<bool>("VR_ProSpiMatchDayCrowd").value_or(false));
    md.extra_shadows.store(!defaults && cfg.get<bool>("VR_ProSpiMatchDayShadowCoverage").value_or(false));
    md.preshadows.store(!defaults && cfg.get<bool>("VR_ProSpiMatchDayPreshadows").value_or(false));
    md.scene_pages.store(!defaults && cfg.get<bool>("VR_ProSpiMatchDayScenePages").value_or(false));
    md.haptics.store(!defaults && cfg.get<bool>("VR_ProSpiMatchDayHaptics").value_or(false));
    md.strength.store(defaults ? 65 : int((std::min)(100u,day::read_number(cfg,"VR_ProSpiMatchDayGain",65))));
    for (unsigned i = 0; i < day::slots; ++i) {
        const auto value = defaults ? 0u : day::read_number(cfg,"VR_ProSpiTVTrim_" + std::to_string(i),0);
        md.trims.rows[i].store(day::decode(value) ? value : 0);
    }
    md.extended.store(!defaults && cfg.get<bool>("VR_ProSpiMatchDayTV").value_or(false));
    if (defaults) {
        md.stand.command.store(day::Command::release);
        md.recorder.enable(false);
    }
}
void VR::save_prospi_matchday(utility::Config& cfg) {
    auto& md = m_matchday;
    {
        std::scoped_lock guard{md.stand.edit};
        md.stand.book.save(cfg);
    }
    cfg.set<bool>("VR_ProSpiMatchDayHaptics",md.haptics.load());
    cfg.set<int>("VR_ProSpiMatchDayGain",md.strength.load());
    cfg.set<bool>("VR_ProSpiMatchDayEase",md.ease.load());
    cfg.set<bool>("VR_ProSpiMatchDayCrowd",md.crowd.load());
    cfg.set<bool>("VR_ProSpiMatchDayShadowCoverage",md.extra_shadows.load());
    cfg.set<bool>("VR_ProSpiMatchDayPreshadows",md.preshadows.load());
    cfg.set<bool>("VR_ProSpiMatchDayScenePages",md.scene_pages.load());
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
    ImGui::TextWrapped("Camera tools require Mode 3 and the automatic camera. Match Day does not switch rendering modes.");
    if (baseball) {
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
        day::toggle("Native Fix page checks (Experimental)",md.scene_pages);
        if (md.scene_pages.load()) {
            ImGui::TextWrapped("Windows DX12, verified eBaseball only. Check resident image pages directly. Other pages keep normal validation.");
        }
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
        const auto edition = m_prospi_subject_edition.load();
        if (!edition) { m_prospi_subject_validate_requested.store(true); }
        if (edition > 0 && uses_prospi_camera_cut_guard()) {
            if (ImGui::Button("Pin this view")) { md.stand.post(day::Command::pin,uevr::prospi::trace::Recorder::clock_ns()); }
            if (md.stand.saved.load() && ImGui::Button("Recall seat")) { md.stand.post(day::Command::recall,uevr::prospi::trace::Recorder::clock_ns()); }
        } else { ImGui::TextDisabled("Waiting for a supported automatic Mode 3 camera"); }
        if (ImGui::Button("Return to game camera")) { md.stand.command.store(day::Command::release); }
        ImGui::TextDisabled("%s",md.stand.active.load() ? "Pinned" : "Game camera");
        if (baseball && edition == int(uevr::prospi::subject::Edition::ebaseball) && uses_prospi_camera_cut_guard()) {
            day::edit_seats(md.stand);
        }
        ImGui::TreePop();
    }
    bool on = md.recorder.enabled.load();
    if (ImGui::Checkbox("Record Mode 3 incidents (session only)",&on)) { md.recorder.enable(on); }
    if (baseball && on) { ImGui::TextWrapped("Sustained drops mark the log. Run capture-prospi.ps1 separately for CPU/GPU traces."); }
    ImGui::Text("Saved windows: %u / %u, plus last %u samples",md.recorder.retained.load(),day::History::count,day::History::capacity);
    static const char* status = "";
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
            status = day::exchange_preset(name,true,[&](auto& cfg) { save_prospi_matchday(cfg); })
                ? "Saved in prospi_matchday." : "Check name, existing file or folder permissions.";
        }
        ImGui::SameLine();
        if (ImGui::Button("Load set")) {
            status = day::exchange_preset(name,false,[&](auto& cfg) { load_prospi_matchday(cfg,false); })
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
