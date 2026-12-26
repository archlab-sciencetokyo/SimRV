/**
 * @file Tui.hpp
 * @brief Interactive TUI console dashboard for RTOS execution mode.
 */
#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "simrv/CompilerHints.hpp"
#include "simrv/core/TelemetrySink.hpp"
#include "simrv/isa/InstructionFields.hpp"
#include "simrv/isa/OperationId.hpp"
#include "simrv/tui/LogBuffer.hpp"
#include "simrv/tui/TuiKey.hpp"
#include "simrv/tui/TuiKeybindings.hpp"
#include "simrv/tui/TuiMission.hpp"
#include "simrv/tui/TuiModal.hpp"
#include "simrv/tui/TuiPreferences.hpp"
#include "simrv/tui/TuiTypes.hpp"
#include "simrv/tui/VirtualTerminal.hpp"
#include "simrv/tui/framework/DirtyDiffEngine.hpp"
#include "simrv/tui/framework/PointerRouter.hpp"
#include "simrv/tui/framework/ScreenBuffer.hpp"
#include "simrv/tui/framework/Subpanel.hpp"
#include "simrv/tui/framework/Workbench.hpp"
#include "simrv/util/WakeupFd.hpp"
#include "simrv/xlen/ScalarTypes.hpp"

namespace simrv::core {
class Machine;
}

namespace simrv::tui {

extern volatile std::sig_atomic_t g_resized;  // NOLINT(avoid-non-const-global-variables)

/**
 * @class Tui
 * @brief Handles ANSI-based split-screen rendering, scrolling, and status display for RTOS mode.
 */
enum class SelectionPane : uint8_t { None, InspectorPane, TerminalPane };

struct SelectionState {
    SelectionPane pane = SelectionPane::None;
    size_t col_idx = 0;
    int col_start_x = 2;
    int content_start_y = 4;
    int content_end_y = 22;
    int pane_width = 80;
    framework::SubpanelBounds bounds{.x = 0, .y = 4, .width = 80, .height = 19};
    int start_x = -1;
    int start_y = -1;
    int end_x = -1;
    int end_y = -1;
    bool is_selecting = false;
    bool is_active = false;
};

class InspectorPane;
class TerminalPane;
class StatusBar;
class LocalTuiBackend;

class Tui : public core::ITelemetrySink, public core::IConsoleSink {
    friend struct TuiTestAccess;

   public:
    static constexpr size_t kTraceBufferSize = 200;
    static constexpr size_t kFlightRecorderHarts = 16;
    static constexpr uint64_t kDetailedExecutionMaxHz = 60;
    explicit Tui(simrv::core::Machine& machine);
    ~Tui() override;

    void clear_selection();
    void copy_active_selection();
    void copy_to_clipboard(std::string_view text);
    [[nodiscard]] auto get_selection_state() const -> const SelectionState& { return selection_; }

    void initialize();
    void shutdown();
    void render(bool force = false);
    void handle_char_write(char ch) override;
    void print_log(const std::string& msg);
    void print_log(const simrv::log::LogRecord& rec);

    void start_ui_thread() override;
    void stop_ui_thread() override;
    void trigger_immediate_render();
    [[nodiscard]] auto is_ui_thread_running() const -> bool override {
        return ui_running_.load(std::memory_order_relaxed);
    }

    void pause_loop() override;
    void unpause_loop() override;
    [[nodiscard]] auto is_tui_paused() const -> bool {
        return paused_.load(std::memory_order_relaxed);
    }

    struct RenderStats {
        uint64_t full_redraws = 0;
        uint64_t differential_redraws = 0;
        uint64_t lines_drawn = 0;
        uint64_t lines_skipped = 0;
        uint64_t throttled_frames = 0;
        uint64_t suppressed_frames = 0;
    };
    [[nodiscard]] auto render_stats() const noexcept -> const RenderStats& { return render_stats_; }
    void request_full_screen_redraw() noexcept { full_screen_redraw_requested_ = true; }
    [[nodiscard]] auto is_page_visible(TuiRegPage page) const noexcept -> bool;

    [[nodiscard]] static auto compute_sixel_dimensions(int panel_cols, int body_rows,
                                                       int cell_width_px, int cell_height_px,
                                                       int source_width = 800,
                                                       int source_height = 600) noexcept
        -> std::pair<int, int>;

    void set_paused(bool p) override;
    [[nodiscard]] auto is_paused() const -> bool override {
        return paused_.load(std::memory_order_relaxed);
    }
    /// Rich per-instruction state is useful while stopped or deliberately stepped slowly.  At
    /// higher rates the UI renders sampled state instead, keeping the simulator hot path lean.
    [[nodiscard]] auto captures_execution_detail() const -> bool override {
        if (is_paused() || is_trace_active()) return true;
        constexpr uint64_t kSlowModeMinDelayUs =
            (1'000'000U + kDetailedExecutionMaxHz - 1) / kDetailedExecutionMaxHz;
        if (step_delay_us_.load(std::memory_order_relaxed) >= kSlowModeMinDelayUs) {
            return pipeline_or_detail_visible_.load(std::memory_order_relaxed);
        }
        return false;
    }
    [[nodiscard]] auto step_delay_us() const -> uint64_t override {
        return step_delay_us_.load(std::memory_order_relaxed);
    }
    void set_step_delay_us(uint64_t delay_us) override {
        step_delay_us_.store(delay_us, std::memory_order_relaxed);
    }
    void set_sim_thread_sleeping(bool s) override {
        sim_thread_is_sleeping_.store(s, std::memory_order_relaxed);
    }
    [[nodiscard]] auto is_sim_thread_sleeping() const -> bool {
        return sim_thread_is_sleeping_.load(std::memory_order_relaxed);
    }
    void on_cycle_completed_slow();
    void on_cycle_completed() override {
        if (simrv::compiler::unlikely(step_delay_us_.load(std::memory_order_relaxed) > 0)) {
            on_cycle_completed_slow();
        }
    }
    void reset_speed_history();
    void apply_mission_speed();

    std::atomic<uint64_t> step_delay_us_{0};
    void open_modal(ModalType type) {
        if (!is_paused()) {
            pause_loop();
        }
        modal_.open(type, inspector_pane_.get(), step_delay_us_.load(std::memory_order_relaxed));
        set_paused(true);
        render(true);
    }
    void open_custom_modal(std::unique_ptr<framework::IModal> modal) {
        if (!is_paused()) {
            pause_loop();
        }
        modal_.open_custom_modal(std::move(modal));
        set_paused(true);
        render(true);
    }
    void close_modal() {
        modal_.close();
        full_screen_redraw_requested_ = true;
        render(true);
    }
    void submit_modal() {
        if (modal_.get_type() == ModalType::ToolPicker) {
            auto const page = modal_.get_selected_tool_page();
            auto const target_slot = static_cast<size_t>(modal_.get_tool_picker_slot());
            modal_.close();
            full_screen_redraw_requested_ = true;
            set_workbench_slot_page(target_slot, page);
            return;
        }
        modal_.submit(
            inspector_pane_.get(), step_delay_us_, [this](TuiRegPage page) { set_reg_page(page); },
            [this](const std::string& status) { set_status_override(status); },
            [this]() { reset_speed_history(); },
            [this](framework::DensityMode mode, TuiThemeStyle theme) {
                density_mode_ = mode;
                modal_.set_density_mode(mode);
                set_theme_style(theme);
                save_preferences();
            });
        full_screen_redraw_requested_ = true;
        render(true);
    }
    [[nodiscard]] auto is_modal_active() const -> bool { return modal_.is_active(); }
    [[nodiscard]] auto get_active_modal() const -> ModalType { return modal_.get_type(); }

    void set_status_override(const std::string& status) override {
        status_override_ = status;
        status_override_expires_at_ =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(2500);
    }
    void set_persistent_status_override(const std::string& status) override {
        status_override_ = status;
        status_override_expires_at_ = std::chrono::steady_clock::time_point::max();
    }
    void clear_status_override() {
        status_override_.clear();
        status_override_expires_at_ = {};
    }

    void apply_layout_preset(LayoutPreset preset);
    void restore_preferences();
    void save_preferences();
    void focus_next_slot();
    void focus_prev_slot();
    [[nodiscard]] auto is_terminal_focused() const noexcept -> bool { return !is_paused(); }
    [[nodiscard]] auto focused_slot() const noexcept -> size_t {
        return workbench_.focused_index();
    }
    [[nodiscard]] auto get_workbench_slots() const noexcept -> const std::vector<WorkbenchSlot>& {
        return workbench_.slots();
    }
    [[nodiscard]] auto workbench() const noexcept -> const framework::Workbench<WorkbenchSlot, 4>& {
        return workbench_;
    }
    [[nodiscard]] auto workbench() noexcept -> framework::Workbench<WorkbenchSlot, 4>& {
        return workbench_;
    }
    [[nodiscard]] auto pointer_router() const noexcept -> const framework::PointerRouter& {
        return pointer_router_;
    }
    [[nodiscard]] auto pointer_router() noexcept -> framework::PointerRouter& {
        return pointer_router_;
    }
    void set_workbench_slot_page(size_t slot_idx, TuiRegPage page);
    /// Cycle the tool page for the given workbench slot (wraps within the slot's category group).
    void cycle_slot_page(size_t slot_idx);
    void open_tool_picker(size_t slot_idx);
    void swap_workbench_slots(size_t slot_a, size_t slot_b);
    void move_focused_column_left();
    void move_focused_column_right();
    auto add_workbench_column() -> bool;
    auto close_focused_column() -> bool;
    auto close_column(size_t slot_idx) -> bool;
    [[nodiscard]] auto focused_page() const -> TuiRegPage;

    void cycle_reg_page(bool reverse = false);
    void cycle_tool_page(bool reverse = false);
    void set_reg_page(TuiRegPage page);
    void toggle_explain();
    using simrv::core::ITelemetrySink::record_flight_instruction;
    using simrv::core::ITelemetrySink::record_instruction;
    void record_instruction(simrv::xlen::VirtAddr pc, simrv::isa::Opcode opcode,
                            simrv::isa::OperationId op_id, uint8_t rd, simrv::xlen::Register rd_val,
                            uint8_t rs1, simrv::xlen::Register rs1_val, uint8_t rs2,
                            simrv::xlen::Register rs2_val, int64_t imm, uint8_t hart) override;
    void record_flight_instruction(simrv::xlen::VirtAddr pc, simrv::isa::Opcode opcode,
                                   simrv::isa::OperationId op_id, uint8_t hart) override;
    /// Export the selected hart's paused architectural state and recent trace as JSON.
    void export_inspection_report();
    void dismiss_mission();
    void restart_mission();
    [[nodiscard]] auto mission_progress() const noexcept -> const MissionProgress& {
        return mission_;
    }
    [[nodiscard]] auto log_buffer() const noexcept -> const LogBuffer& { return log_buffer_; }
    [[nodiscard]] auto log_buffer() noexcept -> LogBuffer& { return log_buffer_; }
    [[nodiscard]] auto is_trace_active() const -> bool override {
        return trace_or_livetrace_active_.load(std::memory_order_relaxed);
    }
    void scroll(int lines);
    void reset_scroll();
    void scroll_inspector(int lines);
    void reset_scroll_inspector();
    [[nodiscard]] auto get_scroll_offset() const -> int { return scroll_offset_; }
    [[nodiscard]] auto get_pane_width() const -> int { return pane_width_cached_; }
    [[nodiscard]] auto get_layout() const -> TuiLayout { return layout_; }
    void adjust_inspector_width(int delta);

    /// Toggle the unified run/terminal-attachment state.
    void toggle_run_state();
    /// Toggle execution mode (IA <-> CA) dynamically without reloading.
    void toggle_execution_mode();
    [[nodiscard]] auto is_terminal_attached() const -> bool { return !is_paused(); }

    [[nodiscard]] auto selected_hart() const -> size_t { return selected_hart_; }
    void select_next_hart();

    void handle_mouse(int x, int y, int b, int raw_x = 0, int raw_y = 0);
    [[nodiscard]] auto is_clickable_at(int x, int y, int term_width, int term_height) const -> bool;
    void update_pointer_shape(bool clickable);

   private:
    void observe_current_pc_symbol();
    auto advance_mission_step() -> bool;
    auto previous_mission_step() -> bool;
    void clear_trace_buffers();
    void sync_mission_checkpoint();
    void apply_mission_guidance_layout();
    void refresh_mission_layout_notice();
    void sync_workbench_slots();
    [[nodiscard]] auto total_snapshot_instruction_count() const -> uint64_t;
    [[nodiscard]] auto total_snapshot_cycle_count() const -> uint64_t;
    struct TraceRecord {
        simrv::xlen::VirtAddr pc{};
        simrv::isa::Opcode opcode{};
        simrv::isa::OperationId op_id{};
        uint8_t rd = 0;
        simrv::xlen::Register rd_val = 0;
        uint8_t rs1 = 0;
        simrv::xlen::Register rs1_val = 0;
        uint8_t rs2 = 0;
        simrv::xlen::Register rs2_val = 0;
        int64_t imm = 0;
        uint64_t sequence = 0;
        uint8_t hart = 0;
        bool detailed = false;
    };

    simrv::core::Machine& machine_;
    std::filesystem::path preferences_path_;

    /// Deliver one terminal byte to the configured guest console endpoint.
    void write_guest_input(uint8_t byte);
    void hold_guest_key(uint16_t keycode, bool shifted = false, bool control = false);
    void release_guest_keys();
    TuiModal modal_;

    std::unique_ptr<InspectorPane> inspector_pane_;
    std::unique_ptr<TerminalPane> terminal_pane_;
    std::unique_ptr<StatusBar> status_bar_;

    int pane_width_cached_ = 62;
    int cached_num_rows_ = 20;
    [[nodiscard]] auto get_terminal_pane_start_line(int num_rows) const -> int;
    [[nodiscard]] auto is_sixel_supported() const -> bool { return sixel_supported_; }
    [[nodiscard]] auto is_display_graphics_supported() const -> bool {
        return sixel_supported_ || kitty_graphics_supported_;
    }

    int user_inspector_width_{-1};
    framework::ColumnWidthOverrides user_column_widths_ = framework::kNoColumnWidthOverrides;
    struct ColumnResizeRecord {
        size_t focused = 0;
        uint8_t count = 0;
        int delta = 0;
        std::array<int, 4> changes{};
    };
    std::vector<ColumnResizeRecord> resize_history_;
    int cell_width_px_ = 8;
    int cell_height_px_ = 16;
    bool sixel_supported_{false};
    bool kitty_graphics_supported_{false};
    uint32_t kitty_image_id_{1};
    bool osc22_pointer_supported_{false};
    bool pointer_is_clickable_{false};
    std::string prior_pointer_shape_{"default"};
    bool sixel_rendered_{false};
    size_t sixel_column_{std::numeric_limits<size_t>::max()};
    int sixel_panel_width_{0};
    int sixel_panel_rows_{0};
    int sixel_panel_x_{0};
    uint64_t sixel_framebuffer_signature_{0};
    std::vector<uint64_t> sixel_strip_signatures_{};
    std::vector<std::string> sixel_cached_strips_{};
    int sixel_cached_width_{0};
    int sixel_cached_height_{0};
    int sixel_cached_source_width_{0};
    std::vector<uint8_t> sixel_strip_masks_{};
    std::vector<int> sixel_src_x_offset_{};
    std::vector<uint8_t> sixel_present_colors_{};
    bool modal_active_last_frame_{false};
    std::optional<size_t> display_mouse_capture_;
    bool display_mouse_pixel_mode_{false};
    std::optional<std::pair<int, int>> display_mouse_last_fb_;
    VirtualTerminal vt_;
    LogBuffer log_buffer_;
    std::vector<std::string> trace_buffer_;
    std::vector<std::string> lines_to_draw_;
    std::vector<std::string> terminal_rows_cache_;
    uint64_t terminal_rows_generation_ = 0;
    int terminal_rows_width_ = 0;
    int terminal_rows_count_ = 0;
    int terminal_rows_start_ = 0;
    std::vector<std::string> last_screen_lines_;
    framework::ScreenBuffer front_buffer_{};
    framework::ScreenBuffer back_buffer_{};
    framework::DirtyDiffEngine diff_engine_{};
    std::atomic<bool> paused_{true};
    MissionProgress mission_;
    bool mission_execution_stopped_{false};
    uint64_t mission_revision_seen_ = 0;
    std::optional<bool> mission_layout_fits_;
    std::optional<simrv::xlen::VirtAddr> mission_breakpoint_addr_;
    bool inspection_overwrite_armed_{false};
    framework::PointerRouter pointer_router_{};
    framework::Workbench<WorkbenchSlot, 4> workbench_{
        {{.page = TuiRegPage::GPR, .scroll_offset = 0},
         {.page = TuiRegPage::CONSOLE, .scroll_offset = 0}}};
    std::vector<WorkbenchSlot>& workbench_slots_ = workbench_.slots();
    size_t& focused_slot_index_ = workbench_.focused_index_ref();
    size_t selected_hart_ = 0;
    TuiLayout layout_ = TuiLayout::Split;
    framework::DensityMode density_mode_ = framework::DensityMode::Auto;
    std::atomic<uint64_t> current_instruction_count_{0};
    std::atomic<bool> trace_or_livetrace_active_{false};
    std::atomic<bool> pipeline_or_detail_visible_{false};
    bool render_in_progress_{false};
    std::string status_override_;
    std::chrono::steady_clock::time_point status_override_expires_at_{};
    int scroll_offset_{0};
    bool terminal_search_active_ = false;
    std::string terminal_search_query_;
    int terminal_search_cursor_ = -1;
    int last_cursor_x_{-1};
    int last_cursor_y_{-1};
    bool last_cursor_visible_{false};
    bool full_screen_redraw_requested_{true};
    RenderStats render_stats_{};
    SelectionState selection_;
    std::chrono::steady_clock::time_point last_click_time_{};
    int last_click_x_ = -1;
    int last_click_y_ = -1;
    int click_count_ = 0;
    std::chrono::steady_clock::time_point last_speed_update_{std::chrono::steady_clock::now()};
    uint64_t last_icount_ = 0;
    uint64_t last_ccount_ = 0;
    uint64_t speed_ips_ = 0;
    uint64_t speed_cps_ = 0;
    double interval_cpi_ = 0.0;
    uint64_t kips_ = 0;
    uint64_t max_kips_ = 0;
    std::vector<uint64_t> kips_history_;

    // Active runtime tracking
    std::chrono::microseconds runtime_duration_{0};
    std::chrono::steady_clock::time_point last_runtime_tick_{};

    struct FlightRing {
        std::array<TraceRecord, kTraceBufferSize> records{};
        std::atomic<uint64_t> write_sequence{0};
    };
    std::array<FlightRing, kFlightRecorderHarts> flight_rings_{};
    std::atomic<uint64_t> flight_sequence_{0};
    std::array<uint64_t, kFlightRecorderHarts> rendered_flight_sequences_{};

    // Dedicated UI render and input thread
    std::jthread ui_thread_;
    std::atomic<bool> ui_running_{false};
    std::atomic<bool> render_requested_{false};
    std::atomic<bool> full_render_requested_{false};
    std::shared_ptr<LocalTuiBackend> backend_;
    simrv::util::WakeupFd ui_wake_;
    bool frame_dirty_ = true;
    std::array<uint8_t, 256> input_bytes_{};
    size_t input_pos_ = 0;
    size_t input_size_ = 0;
    std::array<uint16_t, 3> guest_held_keys_{};
    size_t guest_held_key_count_ = 0;
    std::chrono::steady_clock::time_point guest_key_release_at_{};

    // Thread-safe queues for decoupling writes from simulation
    std::string tx_buffer_;
    std::queue<simrv::tui::LogEntry> log_fifo_;
    mutable std::mutex tui_mutex_;
    mutable std::mutex io_mutex_;

    std::string esc_buf_;
    std::atomic<bool> sim_thread_is_sleeping_{false};
    std::thread::id main_thread_id_;
    std::atomic<bool> processing_ui_input_{false};
    int cached_term_width_ = 0;
    int cached_term_height_ = 0;
    std::chrono::steady_clock::time_point last_draw_time_{};

    void ui_render_loop(const std::stop_token& stop_token);
    // The dedicated UI thread is the sole stdin reader and renderer. Keeping these private
    // prevents simulation and launcher code from racing terminal input or escape parsing.
    void update();
    void update_cache();

    auto consume_control_sequence(uint8_t first_byte) -> bool;
    auto parse_sgr_mouse(const std::string& seq, int& b, int& x, int& y) -> bool;
    auto poll_keyboard(uint8_t& byte_out) -> bool;
    auto format_trace_record(const TraceRecord& rec) -> std::string;
    auto update_trace_active_cache() -> void;
    void drain_trace_records();

    void execute_footer_action(TuiFooterAction action);
    void set_mission_execution_stopped_notice();
    void execute_key_action(KeyAction action);
    void execute_header_action(HeaderHitResult hit);
    [[nodiscard]] auto column_widths(int terminal_width) const -> framework::ColumnWidths;
    auto handle_alt_key(char key, uint8_t byte) -> bool;
    auto handle_arrow_key_sequence() -> bool;
    auto handle_modal_keyboard_input(uint8_t byte, TuiKey key) -> bool;
    auto handle_normal_keyboard_input(uint8_t byte, TuiKey key) -> void;
    auto search_terminal_scrollback(bool reverse) -> bool;
    bool handle_speed_keyboard_input(TuiKey key);
    auto handle_mouse_inspector(int x, int y, int b, bool multi_column = false,
                                bool is_secondary = false, int col_width = 0) -> void;
    void format_trace_inst(const TraceRecord& rec, const std::string& op_name, bool rd_fp,
                           bool rs1_fp, bool rs2_fp, std::string& inst_str,
                           std::string& side_effect);
    void render_update_speed(std::chrono::steady_clock::time_point now);
    void render_build_lines(int inspector_width, int terminal_width, int terminal_rows,
                            int frame_content_rows, TuiRightPanelMode panel_mode);
    [[nodiscard]] auto render_framebuffer_row(int row, int width, int rows) const -> std::string;
    void render_draw_sixel(int display_x, int display_width, int display_rows,
                           std::string& update_cmds);
    void render_draw_kitty(int display_x, int display_width, int display_rows,
                           std::string& update_cmds);
    [[nodiscard]] auto display_coords_to_fb(int x, int y, size_t col_idx, int term_width,
                                            int term_height) const
        -> std::optional<std::pair<int, int>>;
    [[nodiscard]] auto display_pixels_to_fb(int x, int y, size_t col_idx, int term_width,
                                            int term_height, int term_pixel_width = 0,
                                            int term_pixel_height = 0) const
        -> std::optional<std::pair<int, int>>;
    void handle_display_mouse(int x, int y, int b, size_t col_idx, int term_width, int term_height,
                              int raw_x = 0, int raw_y = 0);
    void enable_display_pixel_mouse();
    void init_terminal_raw_mode();
    void detect_terminal_sixel_support(const std::string& resp);
};

}  // namespace simrv::tui
