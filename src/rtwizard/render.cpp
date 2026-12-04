/*                       R E N D E R . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 *
 * This library is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this file; see the file named COPYING for more
 * information.
 */

#include "common.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iomanip>
#include <limits>
#include <locale>
#include <memory>
#include <mutex>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#ifdef HAVE_SYS_STAT_H
#  include <sys/stat.h>
#endif
#ifdef __linux__
#  include <linux/fs.h>
#  include <sys/syscall.h>
#endif

#include "bio.h"
#include "vmath.h"
#include "bn/qmath.h"
#include "bu/app.h"
#include "bu/color.h"
#include "bu/env.h"
#include "bu/file.h"
#include "bu/log.h"
#include "bu/malloc.h"
#include "bu/process.h"
#include "bu/str.h"
#include "bv.h"
#include "dm.h"
#include "dm/fbserv.h"
#include "ged.h"
#include "icv.h"
#include "icv/anim.h"
#include "pkg.h"
#include "raytrace.h"

#include "animation.h"
#include "preset_plan.h"
#include "render.h"
#include "settings.h"

namespace {

namespace fs = std::filesystem;

constexpr int RTWIZARD_DEFAULT_FB_PORT = 0;
constexpr const char *RTWIZARD_DEFAULT_FB_DEVICE = "/dev/mem";
constexpr auto PROCESS_POLL_INTERVAL = std::chrono::milliseconds(10);
constexpr auto PROCESS_TERMINATE_TIMEOUT = std::chrono::milliseconds(1000);
constexpr auto PROCESS_OUTPUT_IDLE_TIMEOUT = std::chrono::milliseconds(50);
constexpr auto FBSERV_GRACEFUL_TIMEOUT = std::chrono::milliseconds(500);
constexpr auto PREVIEW_CANCEL_TIMEOUT = std::chrono::seconds(3);
constexpr size_t PREVIEW_LONG_EDGE = 320;
constexpr char PREVIEW_CANCEL_FILE[] = "preview.cancel";
constexpr char PREVIEW_PLAN_FILE[] = "preview.plan";
constexpr char PREVIEW_WORKER_FILE[] = "preview.worker";
constexpr size_t PROCESS_DRAIN_CHUNK_LIMIT = 64;
constexpr size_t FBSERV_TOKEN_SIZE = 65;
constexpr size_t FBSERV_TLS_PIN_SIZE = 65;
constexpr auto FBSERV_TLS_START_TIMEOUT = std::chrono::milliseconds(5000);

static std::string
drain_process_output(bu_process *process,
    size_t chunk_limit = PROCESS_DRAIN_CHUNK_LIMIT)
{
    std::string output;
    if (!process) return output;

    const int fd = bu_process_fileno(process, BU_PROCESS_STDOUT);
    char buffer[4096];
    size_t chunks = 0;
    while (chunks < chunk_limit && bu_fd_read_ready(fd, 0) > 0) {
        const int count = bu_process_read_n(process, BU_PROCESS_STDOUT,
            sizeof(buffer), buffer);
        if (count <= 0) break;
        output.append(buffer, static_cast<size_t>(count));
        ++chunks;
    }
    return output;
}

static std::string
drain_terminated_process_output(bu_process *process)
{
    std::string output;
    auto idle_deadline = std::chrono::steady_clock::now() +
        PROCESS_OUTPUT_IDLE_TIMEOUT;
    const auto final_deadline = std::chrono::steady_clock::now() +
        PROCESS_TERMINATE_TIMEOUT;

    while (std::chrono::steady_clock::now() < final_deadline) {
        std::string available = drain_process_output(process);
        if (!available.empty()) {
            output.append(available);
            idle_deadline = std::chrono::steady_clock::now() +
                PROCESS_OUTPUT_IDLE_TIMEOUT;
            continue;
        }
        if (std::chrono::steady_clock::now() >= idle_deadline)
            break;
        std::this_thread::sleep_for(PROCESS_POLL_INTERVAL);
    }
    return output;
}

static int
wait_for_process(bu_process *process, std::chrono::milliseconds timeout,
    std::string *output)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (true) {
        std::string available = drain_process_output(process,
            PROCESS_DRAIN_CHUNK_LIMIT);
        if (output) output->append(available);
        const int state = bu_process_poll(process, nullptr);
        if (state != 0) {
            available = drain_process_output(process);
            if (output) output->append(available);
            return state;
        }
        if (timeout.count() == 0 || std::chrono::steady_clock::now() >= deadline)
            return 0;
        std::this_thread::sleep_for(PROCESS_POLL_INTERVAL);
    }
}

static int
stop_process(bu_process **process, std::chrono::milliseconds graceful_timeout,
    std::string *output = nullptr)
{
    if (!process || !*process) return -1;

    int state = wait_for_process(*process, graceful_timeout, output);
    if (state == 1) {
	/* The direct child may exit while descendants still own its output pipe. */
	(void)bu_process_terminate(*process);
    } else {
        (void)bu_process_terminate(*process);
        state = wait_for_process(*process, PROCESS_TERMINATE_TIMEOUT, output);
    }
    if (output) output->append(drain_terminated_process_output(*process));
    return bu_process_wait_n(process,
        state == 1 ? 0 : static_cast<int>(PROCESS_TERMINATE_TIMEOUT.count()));
}

class ProcessGuard {
public:
    explicit ProcessGuard(bu_process *&p) : process(p) {}

    ~ProcessGuard()
    {
        if (!process) return;
        (void)bu_process_terminate(process);
        (void)bu_process_wait_n(&process,
            static_cast<int>(PROCESS_TERMINATE_TIMEOUT.count()));
    }

    ProcessGuard(const ProcessGuard &) = delete;
    ProcessGuard &operator=(const ProcessGuard &) = delete;

private:
    bu_process *&process;
};

static std::string
framebuffer_token()
{
    std::array<char, FBSERV_TOKEN_SIZE> token = {};
    if (fbs_create_token(token.data(), token.size()) != BRLCAD_OK)
        throw std::runtime_error("unable to establish framebuffer session authentication");
    return token.data();
}

static bool
valid_tls_pin(const std::string &pin)
{
    return pin.size() == FBSERV_TLS_PIN_SIZE - 1 &&
        std::all_of(pin.begin(), pin.end(), [](unsigned char character) {
            return std::isxdigit(character) != 0;
        });
}

static fs::path
framebuffer_pin_file()
{
    char path[MAXPATHLEN] = {0};
    FILE *stream = bu_temp_file(path, sizeof(path));
    if (!stream) throw std::runtime_error("unable to create framebuffer TLS pin file");
    if (fclose(stream) != 0)
        throw std::runtime_error("unable to close framebuffer TLS pin file");
    return path;
}

static std::string
wait_for_tls_pin(const fs::path &path, bu_process *process)
{
    const auto deadline = std::chrono::steady_clock::now() +
        FBSERV_TLS_START_TIMEOUT;
    while (std::chrono::steady_clock::now() < deadline) {
        std::ifstream input(path);
        std::string pin;
        if (input && std::getline(input, pin) && valid_tls_pin(pin)) return pin;
        if (process && bu_process_poll(process, nullptr) != 0) break;
        std::this_thread::sleep_for(PROCESS_POLL_INTERVAL);
    }
    return {};
}

static void
delete_tls_pin_file(const fs::path &path)
{
    if (!path.empty())
        (void)bu_file_delete(path.string().c_str());
}

class FramebufferPinFile {
public:
    explicit FramebufferPinFile(bool enabled) :
        filename(enabled ? framebuffer_pin_file() : fs::path()) {}

    ~FramebufferPinFile() { delete_tls_pin_file(filename); }

    const fs::path &path() const { return filename; }

    FramebufferPinFile(const FramebufferPinFile &) = delete;
    FramebufferPinFile &operator=(const FramebufferPinFile &) = delete;

private:
    fs::path filename;
};

struct GuiFramebufferServer {
    bu_process *process = nullptr;
    std::string token;
    std::string tls_pin;
    std::string connection;
};

GuiFramebufferServer gui_framebuffer_server;
std::mutex gui_framebuffer_server_mutex;

static void
stop_gui_framebuffer_server()
{
    if (gui_framebuffer_server.process) {
        (void)stop_process(&gui_framebuffer_server.process,
            std::chrono::milliseconds(0));
    }
    gui_framebuffer_server.token.clear();
    gui_framebuffer_server.tls_pin.clear();
    gui_framebuffer_server.connection.clear();
}

static std::string
gui_framebuffer_server_output()
{
    std::string output;
    if (!gui_framebuffer_server.process) return output;

    output = drain_process_output(gui_framebuffer_server.process);
    return output;
}

class RenderDirectory {
public:
    explicit RenderDirectory(const fs::path &parent)
    {
        constexpr int CREATE_ATTEMPTS = 16;
        std::random_device random;
        for (int attempt = 0; attempt < CREATE_ATTEMPTS; ++attempt) {
            directory = parent / (".rtwizard-" + std::to_string(bu_pid()) +
                "-" + std::to_string(random()) + "-" + std::to_string(random()));
            std::error_code error;
#if defined(_WIN32) && !defined(__CYGWIN__)
            if (fs::create_directory(directory, error))
                return;
            if (!error)
                continue;
#else
            if (mkdir(directory.c_str(), S_IRWXU) == 0)
                return;
            error = std::error_code(errno, std::generic_category());
#endif
            if (error != std::errc::file_exists)
                throw fs::filesystem_error("unable to create render directory", directory, error);
        }
        throw std::runtime_error("unable to reserve a unique render directory in '" +
            parent.string() + "'");
    }

    ~RenderDirectory()
    {
        std::error_code error;
        fs::remove_all(directory, error);
    }

    const fs::path &path() const { return directory; }

    RenderDirectory(const RenderDirectory &) = delete;
    RenderDirectory &operator=(const RenderDirectory &) = delete;

private:
    fs::path directory;
};

class StagedOutput {
public:
    explicit StagedOutput(const fs::path &destination) :
        output(destination), directory(destination.parent_path()),
        temporary(directory.path() / destination.filename()) {}

    const fs::path &path() const { return temporary; }

    void publish(bool replace) const
    {
        std::error_code error;
#if defined(_WIN32) && !defined(__CYGWIN__)
        DWORD flags = MOVEFILE_WRITE_THROUGH;
        if (replace)
            flags |= MOVEFILE_REPLACE_EXISTING;
        if (!MoveFileExW(temporary.c_str(), output.c_str(), flags))
            error = std::error_code(GetLastError(), std::system_category());
#else
        if (replace) {
            fs::rename(temporary, output, error);
        } else {
#if defined(SYS_renameat2) && defined(RENAME_NOREPLACE)
            if (syscall(SYS_renameat2, AT_FDCWD, temporary.c_str(),
                    AT_FDCWD, output.c_str(), RENAME_NOREPLACE) == 0)
                return;
            error = std::error_code(errno, std::generic_category());
            if (error != std::errc::function_not_supported &&
                    error != std::errc::operation_not_supported &&
                    error != std::errc::invalid_argument)
                throw fs::filesystem_error("unable to publish render output", output, error);
#endif
            // Link creation also publishes the file only if the name is still free.
            fs::create_hard_link(temporary, output, error);
        }
#endif
        if (error)
            throw fs::filesystem_error("unable to publish render output", output, error);
    }

private:
    fs::path output;
    RenderDirectory directory;
    fs::path temporary;
};

struct IcvDeleter {
    void operator()(icv_image_t *img) const { if (img) icv_destroy(img); }
};
using Image = std::unique_ptr<icv_image_t, IcvDeleter>;

struct DbDeleter {
    void operator()(db_i *dbip) const { if (dbip) db_close(dbip); }
};
using Database = std::unique_ptr<db_i, DbDeleter>;

struct GedDeleter {
    void operator()(ged *gedp) const { if (gedp) ged_close(gedp); }
};
using GedSession = std::unique_ptr<ged, GedDeleter>;

static void
set_error(char **errmsg, const std::string &message)
{
    if (!errmsg) return;
    *errmsg = bu_strdup(message.c_str());
}

class JobContext {
public:
    JobContext(const rtwizard_render_callbacks *cb, void *data, const char *log_path,
        const char *pid_path, bool console_log, const fs::path &scratch_parent) : callbacks(cb), callback_data(data),
        console(console_log), pid_file(pid_path ? pid_path : ""),
        directory(scratch_parent)
    {
        if (log_path && log_path[0]) {
            log_file.open(log_path, std::ios::trunc);
            if (!log_file) throw std::runtime_error("unable to open render log '" + std::string(log_path) + "'");
        }
    }

    ~JobContext()
    {
        clear_pid();
    }

    bool cancelled() const
    {
        return callbacks && callbacks->cancelled && callbacks->cancelled(callback_data);
    }

    void log(const std::string &message) const
    {
        if (log_file) {
            log_file << message;
            if (message.empty() || message.back() != '\n') log_file << '\n';
            log_file.flush();
        }
        if (callbacks && callbacks->log) callbacks->log(callback_data, message.c_str());
        else if (console && !message.empty()) bu_log("%s%s", message.c_str(), message.back() == '\n' ? "" : "\n");
    }

    void progress(int completed, int total) const
    {
        if (callbacks && callbacks->progress) callbacks->progress(callback_data, completed, total);
    }

    fs::path file(const std::string &name) const { return directory.path() / name; }

    void set_pid(int pid)
    {
        if (pid_file.empty()) return;
        int fd = open(pid_file.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_BINARY, S_IRUSR | S_IWUSR);
        if (fd < 0)
            throw fs::filesystem_error("unable to create render PID file", pid_file,
                std::error_code(errno, std::generic_category()));
        owns_pid_file = true;
        FILE *output = fdopen(fd, "wb");
        if (!output) {
            close(fd);
            throw std::runtime_error("unable to open render PID stream '" + pid_file + "'");
        }
        int written = fprintf(output, "%d\n", pid);
        int closed = fclose(output);
        if (written < 0 || closed != 0)
            throw std::runtime_error("unable to write render PID file '" + pid_file + "'");
    }

    void clear_pid()
    {
        if (owns_pid_file && bu_file_delete(pid_file.c_str()))
            owns_pid_file = false;
    }

private:
    const rtwizard_render_callbacks *callbacks = nullptr;
    void *callback_data = nullptr;
    bool console = false;
    mutable std::ofstream log_file;
    std::string pid_file;
    bool owns_pid_file = false;
    RenderDirectory directory;
};

struct ViewState {
    double size = 1.0;
    quat_t orientation = {0.0, 0.0, 0.0, 1.0};
    point_t eye = VINIT_ZERO;
    double perspective = 0.0;
};

static std::vector<std::string>
table_strings(const bu_ptbl *table)
{
    std::vector<std::string> result;
    if (!table) return result;
    for (size_t i = 0; i < BU_PTBL_LEN(table); ++i) {
        const char *value = reinterpret_cast<const char *>(BU_PTBL_GET(table, i));
        if (value && value[0]) result.emplace_back(value);
    }
    return result;
}

static std::vector<std::string>
rendered_objects(const rtwizard_settings *s, char picture_type)
{
    std::set<std::string> unique;
    const bool use_color = picture_type == '\0' || picture_type == 'A' || picture_type == 'C' ||
	picture_type == 'D' || picture_type == 'E' || picture_type == 'F';
    const bool use_line = picture_type == '\0' || picture_type == 'B' || picture_type == 'C' ||
	picture_type == 'D' || picture_type == 'F';
    const bool use_ghost = picture_type == '\0' || picture_type == 'E' || picture_type == 'F';
    std::vector<const bu_ptbl *> tables;
    if (use_color) tables.push_back(s->color);
    if (use_line) tables.push_back(s->line);
    if (use_ghost) tables.push_back(s->ghost);
    for (const auto *table : tables) {
        for (const std::string &object : table_strings(table)) unique.insert(object);
    }
    return std::vector<std::string>(unique.begin(), unique.end());
}

static ViewState
resolve_view(const rtwizard_settings *s, char picture_type)
{
    std::vector<std::string> objects = rendered_objects(s, picture_type);
    if (objects.empty()) throw std::runtime_error("no rendered objects were specified");

    ViewState result;
    result.perspective = s->perspective < DBL_MAX ? s->perspective : 0.0;
    const bool low_level = s->viewsize < DBL_MAX &&
	s->orientation[0] < DBL_MAX && s->eye_pt[0] < DBL_MAX;
    if (low_level) {
	result.size = s->viewsize;
	HMOVE(result.orientation, s->orientation);
	VMOVE(result.eye, s->eye_pt);
	return result;
    }

    GedSession session(ged_open("db", bu_vls_addr(s->input_file), 1));
    if (!session)
        throw std::runtime_error("unable to open geometry database for view setup");
    for (const std::string &object : objects) {
        const char *arguments[] = {"draw", object.c_str()};
        if (ged_exec_draw(session.get(), 2, arguments) != BRLCAD_OK) {
            const std::string detail = bu_vls_addr(session->ged_result_str);
            throw std::runtime_error("unable to draw '" + object + "' for view setup" +
                (detail.empty() ? std::string() : ": " + detail));
        }
    }
    const char *autoview_arguments[] = {"autoview"};
    if (ged_exec_autoview(session.get(), 1, autoview_arguments) != BRLCAD_OK)
        throw std::runtime_error("unable to calculate an automatic view: " +
            std::string(bu_vls_addr(session->ged_result_str)));
    bview *view = session->ged_gvp;

    vect_t aet = {
        s->az < DBL_MAX ? s->az : 35.0,
        s->el < DBL_MAX ? s->el : 25.0,
        s->tw < DBL_MAX ? s->tw : 0.0
    };
    bv_view_set_aet(view, aet);
    if (s->zoom < DBL_MAX) {
        if (!(s->zoom > 0.0)) {
            throw std::runtime_error("zoom must be positive");
        }
        bv_view_set_size(view, view->gv_size / s->zoom);
    }
    view->gv_perspective = result.perspective;
    if (s->center[0] < DBL_MAX) bv_view_set_center_vec(view, s->center);
    bv_update(view);

    const char *eye_arguments[] = {"get_eyemodel"};
    if (ged_exec_get_eyemodel(session.get(), 1, eye_arguments) != BRLCAD_OK)
        throw std::runtime_error("unable to resolve the renderer eye point: " +
            std::string(bu_vls_addr(session->ged_result_str)));
    result.size = view->gv_size;
    quat_mat2quat(result.orientation, view->gv_rotation);
    double parsed_size = 0.0;
    quat_t parsed_orientation;
    if (std::sscanf(bu_vls_addr(session->ged_result_str),
            "viewsize %lf;\norientation %lf %lf %lf %lf;\neye_pt %lf %lf %lf;",
            &parsed_size, &parsed_orientation[0], &parsed_orientation[1],
            &parsed_orientation[2], &parsed_orientation[3], &result.eye[0],
            &result.eye[1], &result.eye[2]) != 8)
        throw std::runtime_error("libged returned an invalid renderer view description");
    return result;
}

static std::string
numbers(const fastf_t *values, size_t count, char separator = ' ')
{
    std::ostringstream stream;
    stream << std::setprecision(17);
    for (size_t i = 0; i < count; ++i) {
        if (i) stream << separator;
        stream << values[i];
    }
    return stream.str();
}

static int
run_process(JobContext &job, const std::vector<std::string> &arguments,
    int timeout_seconds)
{
    if (arguments.empty()) throw std::runtime_error("internal error: empty subprocess command");
    if (timeout_seconds < 0) throw std::runtime_error("internal error: negative process timeout");
    if (job.cancelled()) throw std::runtime_error("render cancelled");

    std::vector<const char *> argv;
    for (const std::string &argument : arguments) argv.push_back(argument.c_str());
    argv.push_back(nullptr);
    std::ostringstream command_log;
    command_log << "Running";
    for (const std::string &argument : arguments) command_log << ' ' << argument;
    job.log(command_log.str());

    bu_process *process = nullptr;
    const ProcessGuard process_guard(process);
    bu_process_create(&process, argv.data(), BU_PROCESS_OUT_EQ_ERR | BU_PROCESS_HIDE_WINDOW);
    if (!process) throw std::runtime_error("unable to start render subprocess");
    job.set_pid(bu_process_pid(process));

    bu_process_file_close(process, BU_PROCESS_STDIN);

    std::string output;
    const auto start = std::chrono::steady_clock::now();
    const auto timeout = std::chrono::seconds(timeout_seconds);
    int state = 0;
    bool cancelled = false;
    bool timed_out = false;
    while (state == 0) {
        std::string available = drain_process_output(process,
            PROCESS_DRAIN_CHUNK_LIMIT);
        output.append(available);
        if (!available.empty()) job.log(available);

        state = bu_process_poll(process, nullptr);
        if (state == 0) {
            cancelled = job.cancelled();
            timed_out = timeout_seconds > 0 &&
                std::chrono::steady_clock::now() - start >= timeout;
        }
        if (state != 0 || cancelled || timed_out) break;
        if (available.empty()) std::this_thread::sleep_for(PROCESS_POLL_INTERVAL);
    }

    if (state < 0 || cancelled || timed_out) {
        std::string trailing;
        (void)stop_process(&process, std::chrono::milliseconds(0), &trailing);
        output.append(trailing);
        if (!trailing.empty()) job.log(trailing);
        job.clear_pid();
        if (cancelled) throw std::runtime_error("render cancelled");
        if (timed_out) {
            throw std::runtime_error(fs::path(arguments.front()).filename().string() +
                " exceeded the " + std::to_string(timeout_seconds) + " second process timeout");
        }
        throw std::runtime_error("unable to monitor render subprocess");
    }

    /* Stop any descendants that retained the output pipe after the direct
     * renderer exited, then drain all bytes they published before teardown. */
    (void)bu_process_terminate(process);
    std::string trailing = drain_terminated_process_output(process);
    output.append(trailing);
    if (!trailing.empty()) job.log(trailing);
    const int status = bu_process_wait_n(&process, 0);
    job.clear_pid();
    if (job.cancelled()) throw std::runtime_error("render cancelled");
    if (status != 0) {
        std::ostringstream message;
        message << fs::path(arguments.front()).filename().string() << " failed with status " << status;
        if (!output.empty()) message << ": " << output;
        throw std::runtime_error(message.str());
    }
    return status;
}

static std::string
executable(const char *name)
{
    const char *path = bu_dir(nullptr, 0, BU_DIR_BIN, name, BU_DIR_EXT, nullptr);
    if (!path || !path[0]) throw std::runtime_error(std::string("unable to locate ") + name);
    return path;
}

static std::vector<std::string>
base_command(const rtwizard_settings *s, const ViewState &view, const char *program,
    const fs::path &output, const std::string &cut_plane, const fs::path &animation_file)
{
    const size_t width = s->width_set ? s->width : (s->size_set ? s->size : s->width);
    const size_t height = s->height_set ? s->height : (s->size_set ? s->size : s->height);
    std::vector<std::string> command = {executable(program), "-w", std::to_string(width),
        "-n", std::to_string(height)};
    if (s->benchmark) command.push_back("-B");
    if (s->cpus > 0) {
        command.push_back("-P");
        command.push_back(std::to_string(s->cpus));
    }
    if (!animation_file.empty()) command.insert(command.end(), {"--animation-file", animation_file.string()});
    if (!cut_plane.empty()) {
        command.push_back("-k");
        command.push_back(cut_plane);
    }
    command.insert(command.end(), {"-o", output.string(), "-V",
        std::to_string(static_cast<double>(width) / static_cast<double>(height)),
        "-R", "-A", "0.9", "-p", std::to_string(view.perspective),
        "-c", "viewsize " + std::to_string(view.size),
        "-c", "orientation " + numbers(view.orientation, 4),
        "-c", "eye_pt " + numbers(view.eye, 3)});
    return command;
}

static std::array<unsigned char, 3>
color_chars(const bu_color *color)
{
    std::array<unsigned char, 3> value = {0, 0, 0};
    bu_color_to_rgb_chars(color, value.data());
    return value;
}

static std::string
color_string(const std::array<unsigned char, 3> &color, char separator)
{
    return std::to_string(color[0]) + separator + std::to_string(color[1]) + separator + std::to_string(color[2]);
}

static Image
blank_image(size_t width, size_t height, const std::array<unsigned char, 3> &color)
{
    Image image(icv_create(width, height, ICV_COLOR_SPACE_RGB));
    if (!image) throw std::runtime_error("unable to allocate render image");
    for (size_t pixel = 0; pixel < width * height; ++pixel) {
        for (size_t channel = 0; channel < 3; ++channel)
            image->data[pixel * 3 + channel] = static_cast<double>(color[channel]) / 255.0;
    }
    return image;
}

static Image
copy_image(const icv_image_t *source)
{
    Image image(icv_create(source->width, source->height, source->color_space));
    if (!image || image->channels != source->channels)
        throw std::runtime_error("unable to copy render image");
    std::copy(source->data, source->data + source->width * source->height * source->channels,
        image->data);
    return image;
}

static Image
read_pix(const fs::path &path, size_t width, size_t height)
{
    Image image(icv_read(path.string().c_str(), BU_MIME_IMAGE_PIX, width, height));
    if (!image) throw std::runtime_error("unable to read renderer output '" + path.string() + "'");
    // A later frame must open a fresh PIX file. Renderers treat existing
    // output as a partial frame to resume.
    if (!bu_file_delete(path.string().c_str()))
	throw std::runtime_error("unable to release renderer output '" + path.string() + "'");
    return image;
}

static bool
pixel_matches(const icv_image_t *image, size_t pixel, const std::array<unsigned char, 3> &color)
{
    for (size_t channel = 0; channel < 3; ++channel) {
        int value = static_cast<int>(std::lround(std::clamp(image->data[pixel * 3 + channel], 0.0, 1.0) * 255.0));
        if (value != static_cast<int>(color[channel])) return false;
    }
    return true;
}

static void
overlay_non_background(icv_image_t *base, const icv_image_t *overlay,
    const std::array<unsigned char, 3> &background,
    const std::array<unsigned char, 3> &foreground, bool mask_only)
{
    const size_t pixels = base->width * base->height;
    for (size_t pixel = 0; pixel < pixels; ++pixel) {
        if (!pixel_matches(overlay, pixel, background)) {
            for (size_t channel = 0; channel < 3; ++channel) {
                base->data[pixel * 3 + channel] = mask_only ?
                    static_cast<double>(foreground[channel]) / 255.0 :
                    overlay->data[pixel * 3 + channel];
            }
        }
    }
}

static Image
render_rt(JobContext &job, const rtwizard_settings *s, const ViewState &view,
    const std::vector<std::string> &objects, const std::string &name,
    const std::string &cut_plane, const fs::path &animation_file)
{
    const size_t width = s->width_set ? s->width : (s->size_set ? s->size : s->width);
    const size_t height = s->height_set ? s->height : (s->size_set ? s->size : s->height);
    const auto background = color_chars(s->bkg_color);
    fs::path output = job.file(name + ".pix");
    std::vector<std::string> command = base_command(s, view, "rt", output, cut_plane, animation_file);
    command.insert(command.end(), {"-C", color_string(background, '/')});
    if (s->ao_samples > 0) {
        std::string ambient = "set ambSamples=" + std::to_string(s->ao_samples);
        if (s->ao_radius > 0.0) ambient += " ambRadius=" + std::to_string(s->ao_radius);
        command.insert(command.end(), {"-c", ambient});
    }
    command.push_back(bu_vls_addr(s->input_file));
    command.insert(command.end(), objects.begin(), objects.end());
    run_process(job, command, s->process_timeout);
    return read_pix(output, width, height);
}

static Image
render_edge(JobContext &job, const rtwizard_settings *s, const ViewState &view,
    const std::vector<std::string> &objects, const std::vector<std::string> &occluders,
    const std::string &name, const std::string &cut_plane, const fs::path &animation_file,
    std::array<unsigned char, 3> &edge_background,
    std::array<unsigned char, 3> &edge_foreground, bool &mask_only)
{
    const size_t width = s->width_set ? s->width : (s->size_set ? s->size : s->width);
    const size_t height = s->height_set ? s->height : (s->size_set ? s->size : s->height);
    edge_foreground = color_chars(s->line_color);
    edge_background = occluders.empty() ? color_chars(s->bkg_color) : color_chars(s->non_line_color);
    std::array<unsigned char, 3> render_foreground = edge_foreground;
    mask_only = render_foreground == edge_background;
    if (mask_only) {
        render_foreground = {{static_cast<unsigned char>(255 - edge_background[0]),
            static_cast<unsigned char>(255 - edge_background[1]),
            static_cast<unsigned char>(255 - edge_background[2])}};
    }
    fs::path output = job.file(name + ".pix");
    std::vector<std::string> command = base_command(s, view, "rtedge", output, cut_plane, animation_file);
    command.insert(command.end(), {"-c", "set fg=" + color_string(render_foreground, ','),
        "-c", "set bg=" + color_string(edge_background, ',')});
    if (!occluders.empty()) {
        std::ostringstream list;
        for (size_t i = 0; i < occluders.size(); ++i) {
            if (i) list << ' ';
            list << occluders[i];
        }
        command.insert(command.end(), {"-c", "set om=" + std::to_string(s->occlusion),
            "-c", "set oo=\\\"" + list.str() + "\\\""});
    }
    command.push_back(bu_vls_addr(s->input_file));
    command.insert(command.end(), objects.begin(), objects.end());
    run_process(job, command, s->process_timeout);
    return read_pix(output, width, height);
}

static Image
compose_frame(JobContext &job, const rtwizard_settings *s, const ViewState &view,
    const std::string &cut_plane, char picture_type, const fs::path &animation_file = {})
{
    const size_t width = s->width_set ? s->width : (s->size_set ? s->size : s->width);
    const size_t height = s->height_set ? s->height : (s->size_set ? s->size : s->height);
    const auto background = color_chars(s->bkg_color);
    const bool use_color = picture_type == '\0' || picture_type == 'A' || picture_type == 'C' ||
	picture_type == 'D' || picture_type == 'E' || picture_type == 'F';
    const bool use_line = picture_type == '\0' || picture_type == 'B' || picture_type == 'C' ||
	picture_type == 'D' || picture_type == 'F';
    const bool use_ghost = picture_type == '\0' || picture_type == 'E' || picture_type == 'F';
    const auto colors = use_color ? table_strings(s->color) : std::vector<std::string>();
    const auto ghosts = use_ghost ? table_strings(s->ghost) : std::vector<std::string>();
    const auto edges = use_line ? table_strings(s->line) : std::vector<std::string>();
    std::vector<std::string> occluders = colors;
    occluders.insert(occluders.end(), ghosts.begin(), ghosts.end());
    std::sort(occluders.begin(), occluders.end());
    occluders.erase(std::unique(occluders.begin(), occluders.end()), occluders.end());

    Image result = colors.empty() ? blank_image(width, height, background) :
        render_rt(job, s, view, colors, "color", cut_plane, animation_file);

    if (!ghosts.empty()) {
        Image ghost = render_rt(job, s, view, ghosts, "ghost", cut_plane, animation_file);
        Image occupied = render_rt(job, s, view, occluders, "occupied", cut_plane, animation_file);
        Image color_only = copy_image(result.get());
        const double gamma = s->ghost_intensity;
        if (!(gamma > 0.0)) throw std::runtime_error("ghost intensity must be positive");
        const size_t pixels = width * height;
        for (size_t pixel = 0; pixel < pixels; ++pixel) {
            const double gray = 0.26 * ghost->data[pixel * 3] +
                0.66 * ghost->data[pixel * 3 + 1] + 0.08 * ghost->data[pixel * 3 + 2];
            /* Match libicv's byte encoding: lrint obeys round-to-even for
             * exact half values, which matters for the historical ghost
             * recipe's weighted CRT conversion. */
            const int gray_byte = static_cast<int>(std::lrint(std::clamp(gray, 0.0, 1.0) * 255.0));
            const int faded_byte = static_cast<int>(std::floor(
                std::clamp(std::pow((gray_byte + 4.0) / 259.0, 1.0 / gamma) * 255.0,
                    0.0, 255.0) + 0.5));
            const double faded = static_cast<double>(faded_byte) / 255.0;
            const bool color_bg = pixel_matches(color_only.get(), pixel, background);
            const bool occupied_bg = pixel_matches(occupied.get(), pixel, background);
            for (size_t channel = 0; channel < 3; ++channel) {
                const double merged = color_bg ? faded : color_only->data[pixel * 3 + channel];
                result->data[pixel * 3 + channel] = occupied_bg ?
                    color_only->data[pixel * 3 + channel] : merged;
            }
        }
    }

    if (!edges.empty()) {
        std::array<unsigned char, 3> edge_background;
        std::array<unsigned char, 3> edge_foreground;
        bool mask_only = false;
        Image edge = render_edge(job, s, view, edges, occluders, "edges", cut_plane, animation_file,
            edge_background, edge_foreground, mask_only);
        if (colors.empty() && ghosts.empty() && !mask_only) {
            result = std::move(edge);
        } else {
            overlay_non_background(result.get(), edge.get(), edge_background,
                edge_foreground, mask_only);
        }
    }
    return result;
}

static int
write_framebuffer(JobContext &job, const rtwizard_settings *s, const icv_image_t *image)
{
    const int width = static_cast<int>(image->width);
    const int height = static_cast<int>(image->height);
    const bool tcp_requested = s->port >= 0;
    const bool existing_target = bu_vls_strlen(s->fb_target) > 0;
    if (!existing_target && !tcp_requested && !bu_vls_strlen(s->fb_dev)) return 0;
    const std::string device = bu_vls_strlen(s->fb_dev) ?
        bu_vls_addr(s->fb_dev) : RTWIZARD_DEFAULT_FB_DEVICE;

    bu_process *server = nullptr;
    const ProcessGuard server_guard(server);
    std::unique_ptr<struct fb, decltype(&fb_close)> framebuffer(nullptr, &fb_close);
    std::string server_token;
    std::string target;
    std::string existing_server_error;
    constexpr int open_attempts = 30;
    constexpr auto open_retry_delay = std::chrono::milliseconds(100);
    std::unique_lock<std::mutex> gui_server_lock(gui_framebuffer_server_mutex,
        std::defer_lock);

    auto open_framebuffer = [&](const std::string &connection, bu_process *process = nullptr,
        const std::string &auth_token = std::string(),
        const std::string &tls_pin = std::string()) {
        for (int attempt = 0; attempt < open_attempts && !framebuffer; ++attempt) {
            if (!tls_pin.empty()) {
                framebuffer.reset(fb_open_with_auth_and_tls(connection.c_str(), width,
                    height, auth_token.c_str(), tls_pin.c_str()));
            } else {
                framebuffer.reset(auth_token.empty() ? fb_open(connection.c_str(), width, height) :
                    fb_open_with_auth(connection.c_str(), width, height, auth_token.c_str()));
            }
            if (framebuffer || (process && !bu_process_alive(process))) break;
            if (attempt + 1 < open_attempts) std::this_thread::sleep_for(open_retry_delay);
        }
        return framebuffer != nullptr;
    };

    auto stop_server = [&](bool graceful = false) {
        if (!server) return;
        std::string output;
        (void)stop_process(&server,
            graceful ? FBSERV_GRACEFUL_TIMEOUT : std::chrono::milliseconds(0),
            &output);
        if (!output.empty()) job.log(output);
        job.clear_pid();
    };

    auto launch_server = [&](const std::vector<std::string> &command, const std::string &connection,
        const std::string &auth_token) {
        const bool use_tls = connection.rfind("ipc:", 0) != 0 && getenv("FBSERV_TLS");
        const FramebufferPinFile pin_file(use_tls);
        std::string tls_pin;
        std::vector<const char *> argv;
        for (const std::string &argument : command) argv.push_back(argument.c_str());
        argv.push_back(nullptr);
        std::vector<std::string> env_storage = {"FBSERV_TOKEN=" + auth_token};
        if (use_tls) {
            env_storage.push_back("FBSERV_TLS_PIN_FILE=" + pin_file.path().string());
        }
        std::vector<const char *> env_overrides;
        for (const std::string &entry : env_storage) env_overrides.push_back(entry.c_str());
        env_overrides.push_back(nullptr);
        struct bu_process_create_info create_info = {};
        create_info.opts = BU_PROCESS_OUT_EQ_ERR | BU_PROCESS_HIDE_WINDOW;
        create_info.env_overrides = env_overrides.data();
        bu_process_create_ex(&server, argv.data(), &create_info);
        if (!server) {
            throw std::runtime_error("unable to start framebuffer server");
        }
        bu_process_file_close(server, BU_PROCESS_STDIN);
        job.set_pid(bu_process_pid(server));
        if (use_tls) {
            tls_pin = wait_for_tls_pin(pin_file.path(), server);
            if (tls_pin.empty()) {
                stop_server();
                return false;
            }
        }
        (void)open_framebuffer(connection, server, auth_token, tls_pin);
        if (!framebuffer) stop_server();
        return framebuffer != nullptr;
    };

    auto ensure_server_token = [&]() {
        if (server_token.empty()) server_token = framebuffer_token();
    };

    if (existing_target) {
        target = bu_vls_addr(s->fb_target);
        gui_server_lock.lock();
        bu_process *process = gui_framebuffer_server.connection == target ?
            gui_framebuffer_server.process : nullptr;
        if (!process) gui_server_lock.unlock();
        const std::string &auth_token = process ? gui_framebuffer_server.token : server_token;
        const std::string tls_pin = process ? gui_framebuffer_server.tls_pin : std::string();
        (void)open_framebuffer(target, process, auth_token, tls_pin);
        if (!framebuffer && process && !bu_process_alive(process))
            existing_server_error = gui_framebuffer_server_output();
        if (framebuffer) job.log("Using existing framebuffer " + target + ".\n");
    } else if (!tcp_requested) {
        char ipc_addr[512] = {0};
        if (pkg_ipc_addr(ipc_addr, sizeof(ipc_addr), "rtwizard-fbserv") == 0) {
            ensure_server_token();
            target = std::string("ipc:") + ipc_addr;
            std::vector<std::string> command = {executable("fbserv"), "-A", "-w", std::to_string(width),
                "-n", std::to_string(height), "-I", ipc_addr, "-F", device};
            job.log("Starting managed framebuffer server over local IPC: " + std::string(ipc_addr) + "\n");
            (void)launch_server(command, target, server_token);
        } else {
            job.log("Local framebuffer IPC is unavailable on this platform.\n");
        }
    }

    if (!framebuffer && !existing_target) {
        const int port = tcp_requested ? s->port : RTWIZARD_DEFAULT_FB_PORT;
        target = std::to_string(port);
        framebuffer.reset(fb_open(target.c_str(), width, height));
        if (framebuffer) {
            job.log("Using existing TCP framebuffer server on port " + target + ".\n");
        } else {
            ensure_server_token();
            std::vector<std::string> command = {executable("fbserv"), "-A", "-w", std::to_string(width),
                "-n", std::to_string(height), "-p", target, "-F", device};
            job.log("Starting managed TCP framebuffer server on port " + target + ".\n");
            (void)launch_server(command, target, server_token);
        }
    }
    if (!framebuffer) {
        stop_server();
        std::string message = "unable to open framebuffer '" + target + "'";
        if (!existing_server_error.empty()) message += ": " + existing_server_error;
        throw std::runtime_error(message);
    }
    std::vector<unsigned char> pixels(image->width * image->height * 3);
    for (size_t i = 0; i < pixels.size(); ++i)
        pixels[i] = static_cast<unsigned char>(std::lround(std::clamp(image->data[i], 0.0, 1.0) * 255.0));
    int written = fb_writerect(framebuffer.get(), 0, 0, static_cast<int>(image->width),
        static_cast<int>(image->height), pixels.data());
    if (server) {
        /* MSG_FBFREE asks fbserv to leave its service loop and close the
         * opaque IPC listener, including its filesystem endpoint. */
        (void)fb_free(framebuffer.release());
        stop_server(true);
    }
    if (written < 0) throw std::runtime_error("unable to write rendered image to framebuffer");
    return 0;
}

static void
write_image_atomic(const fs::path &output, icv_image_t *image, bool replace)
{
    const StagedOutput staged(output);
    if (icv_write(image, staged.path().string().c_str(), BU_MIME_IMAGE_AUTO) != 0)
	throw std::runtime_error("unable to write output image '" + output.string() + "'");
    staged.publish(replace);
}

static void
write_text(const fs::path &path, const std::string &text)
{
    std::ofstream output(path, std::ios::binary);
    output << text;
    output.close();
    if (!output) throw std::runtime_error("unable to write '" + path.string() + "'");
}

static icv_anim_format_t
animation_format(const char *path)
{
    const char *extension = strrchr(path, '.');
    if (!extension) return ICV_ANIM_UNKNOWN;
    if (BU_STR_EQUIV(extension, ".png") || BU_STR_EQUIV(extension, ".apng")) return ICV_ANIM_APNG;
    if (BU_STR_EQUIV(extension, ".avi") || BU_STR_EQUIV(extension, ".mjpg")) return ICV_ANIM_MJPG;
    if (BU_STR_EQUIV(extension, ".gif")) return ICV_ANIM_GIF;
    return ICV_ANIM_UNKNOWN;
}

static void
object_bounds(db_i *dbip, const std::vector<std::string> &objects, const mat_t transform,
    point_t minimum, point_t maximum)
{
    std::vector<const char *> names;
    for (const auto &object : objects) names.push_back(object.c_str());
    struct bu_vls message = BU_VLS_INIT_ZERO;
    const int status = rt_obj_bounds_mat(&message, dbip, static_cast<int>(names.size()),
	names.data(), 0, transform, RT_OBJ_BOUNDS_IGNORE_INFINITE, minimum, maximum);
    const std::string detail = bu_vls_addr(&message);
    bu_vls_free(&message);
    if (status != BRLCAD_OK)
	throw std::runtime_error("unable to determine animation bounds: " + detail);
}

static std::pair<double, double>
projected_bounds(db_i *dbip, const std::vector<std::string> &objects, const vect_t direction)
{
    vect_t reference, xaxis, yaxis;
    if (std::fabs(direction[Z]) < 0.9) VSET(reference, 0.0, 0.0, 1.0);
    else VSET(reference, 0.0, 1.0, 0.0);
    VCROSS(xaxis, reference, direction);
    VUNITIZE(xaxis);
    VCROSS(yaxis, direction, xaxis);
    VUNITIZE(yaxis);
    mat_t projection;
    MAT_IDN(projection);
    VMOVE(&projection[0], xaxis);
    VMOVE(&projection[4], yaxis);
    VMOVE(&projection[8], direction);

    point_t minimum, maximum;
    object_bounds(dbip, objects, projection, minimum, maximum);
    return {minimum[Z], maximum[Z]};
}

static AnimationFrame
frame_view(const ViewState &view)
{
    return make_animation_frame(0.0, view.size, {V4ARGS(view.orientation)}, {V3ARGS(view.eye)}, view.perspective);
}

static AnimationPlan
plan_animation(const rtwizard_settings *s, const ViewState &view, db_i *dbip, char picture_type)
{
    const AnimationFrame base = frame_view(view);
    if (bu_vls_strlen(s->animation_tracks))
	return rtwizard_track_plan(s, base, dbip->dbi_local2base);

    PresetSettings preset;
    preset.preset = s->cut_steps ? "cut" : bu_vls_addr(s->animation_preset);
    preset.duration = s->animation.duration > 0.0 ? s->animation.duration : RTWIZARD_ANIMATION_DURATION_DEFAULT;
    preset.fps = s->animation_fps;
    preset.frame_count = s->animation.frames;
    preset.cyclic_override = s->animation.cyclic;
    preset.plays = s->animation.plays;
    preset.eye = base.eye;
    preset.orientation = base.orientation;
    preset.viewsize = view.size;
    preset.perspective = view.perspective;
    preset.objects = rendered_objects(s, picture_type);

    PresetSceneFacts facts;
    if (preset.preset == "cut") {
	preset.cut_steps = s->cut_steps;
	preset.width = s->width_set ? s->width : (s->size_set ? s->size : s->width);
	preset.height = s->height_set ? s->height : (s->size_set ? s->size : s->height);
	vect_t direction;
	if (s->cut_direction_set) {
	    VMOVE(direction, s->cut_direction);
	} else {
	    mat_t rotation;
	    quat_quat2mat(rotation, view.orientation);
	    VREVERSE(direction, &rotation[8]);
	}
	preset.direction = {V3ARGS(direction)};
	normalize_animation_vector(preset.direction, "cut direction");
	VMOVE(direction, preset.direction.data());
	facts.sweep = projected_bounds(dbip, preset.objects, direction);
    } else {
	const bool orbit = preset.preset == "orbit";
	const fastf_t *axis = orbit ? s->animation.orbit_axis : s->animation.turntable_axis;
	const fastf_t *center = orbit ? s->animation.orbit_center : s->animation.turntable_center;
	preset.axis = {V3ARGS(axis)};
	preset.angle = orbit ? s->animation.orbit_angle : s->animation.turntable_angle;
	if (orbit) {
	    preset.has_radius = s->animation.orbit_radius < DBL_MAX;
	    preset.radius = s->animation.orbit_radius;
	    preset.has_elevation = s->animation.orbit_elevation < DBL_MAX;
	    preset.elevation = s->animation.orbit_elevation;
	} else {
	    preset.object = bu_vls_addr(s->turntable_object);
	}
	point_t pivot;
	if (center[0] < DBL_MAX) {
	    VMOVE(pivot, center);
	} else {
	    point_t minimum, maximum;
	    const std::vector<std::string> objects = preset.object.empty() ?
		preset.objects : std::vector<std::string>{preset.object};
	    object_bounds(dbip, objects, nullptr, minimum, maximum);
	    VADD2SCALE(pivot, minimum, maximum, 0.5);
	}
	facts.center = {V3ARGS(pivot)};
    }
    return plan_animation_preset(preset, facts);
}

static uint64_t
digest_bytes(uint64_t hash, const char *bytes, size_t count)
{
    constexpr uint64_t fnv_prime = UINT64_C(1099511628211);
    for (size_t i = 0; i < count; ++i) {
	hash ^= static_cast<unsigned char>(bytes[i]);
	hash *= fnv_prime;
    }
    return hash;
}

constexpr uint64_t FNV_OFFSET = UINT64_C(14695981039346656037);

static std::string
file_digest(const fs::path &path)
{
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("unable to read '" + path.string() + "'");
    uint64_t hash = FNV_OFFSET;
    std::array<char, BUFSIZ> buffer;
    while (input.read(buffer.data(), buffer.size()) || input.gcount())
	hash = digest_bytes(hash, buffer.data(), static_cast<size_t>(input.gcount()));
    if (input.bad()) throw std::runtime_error("unable to read '" + path.string() + "'");
    return std::to_string(hash);
}

static std::string
frame_signature(const rtwizard_settings *s, const AnimationPlan &plan, char picture_type,
    size_t width, size_t height)
{
    std::ostringstream signature;
    signature.imbue(std::locale::classic());
    signature << std::setprecision(std::numeric_limits<double>::max_digits10)
	<< "rtwizard-native-frame-v1 " << file_digest(bu_vls_addr(s->input_file))
	<< ' ' << picture_type << ' ' << width << ' ' << height
	<< ' ' << s->benchmark << ' ' << s->cpus << ' ' << s->occlusion
	<< ' ' << s->ghost_intensity << ' ' << s->ao_samples << ' ' << s->ao_radius;
    for (const auto *color : {s->bkg_color, s->line_color, s->non_line_color})
	signature << ' ' << color_string(color_chars(color), '/');
    for (const auto *table : {s->color, s->ghost, s->line}) {
	const auto objects = table_strings(table);
	signature << ' ' << objects.size();
	for (const auto &object : objects) signature << ' ' << std::quoted(object);
    }
    signature << ' ' << plan.fps << ' ' << plan.duration << ' ' << plan.cyclic
	<< ' ' << plan.plays << ' ' << plan.frames.size() << '\n';
    for (const auto &frame : plan.frames) {
	signature << frame.time << ' ' << frame.viewsize << ' ' << frame.perspective;
	for (double v : frame.orientation) signature << ' ' << v;
	for (double v : frame.eye) signature << ' ' << v;
	signature << ' ' << std::quoted(frame.cut_plane) << ' ' << frame.operations.size() << '\n';
	for (const auto &operation : frame.operations) signature << operation_command(operation) << '\n';
    }
    const std::string description = signature.str();
    return std::to_string(digest_bytes(FNV_OFFSET, description.data(), description.size()));
}

static fs::path
frame_path(const fs::path &directory, size_t frame)
{
    std::ostringstream name;
    name << "frame-" << std::setfill('0') << std::setw(6) << frame << ".png";
    return directory / name.str();
}

static Image
read_saved_frame(const fs::path &path, const std::string &signature, size_t width, size_t height)
{
    std::ifstream input(path.string() + ".rtwizard", std::ios::binary);
    if (!input || !fs::is_regular_file(path)) return {};
    const std::string marker((std::istreambuf_iterator<char>(input)), {});
    const std::string digest = file_digest(path);
    if (marker != digest + '\n' + signature) return {};
    Image image(icv_read(path.string().c_str(), BU_MIME_IMAGE_PNG, 0, 0));
    if (image && image->width == width && image->height == height && file_digest(path) == digest)
	return image;
    return {};
}

static void
render_animation(JobContext &job, const rtwizard_settings *s, const ViewState &view, db_i *dbip,
    char picture_type, const rtwizard_render_callbacks *callbacks, void *callback_data)
{
    const fs::path output(bu_vls_addr(s->output_file));
    const fs::path directory(bu_vls_addr(s->frame_dir));
    if (output.empty() && directory.empty())
	throw std::runtime_error("animation requires a file output or frame directory");
    size_t width = s->width_set ? s->width : (s->size_set ? s->size : s->width);
    size_t height = s->height_set ? s->height : (s->size_set ? s->size : s->height);
    if (width > UINT32_MAX || height > UINT32_MAX)
	throw std::runtime_error("animation dimensions are too large");

    const AnimationPlan plan = plan_animation(s, view, dbip, picture_type);
    rtwizard_settings preview_settings;
    if (s->preview_worker) {
	if (output.empty()) {
	    // Plan at the final size so size-dependent parameters, such as cut
	    // margins, are identical to those used in the actual animation.
	    const double scale = std::min(0.5, static_cast<double>(PREVIEW_LONG_EDGE) / std::max(width, height));
	    width = std::max<size_t>(1, std::lround(width * scale));
	    height = std::max<size_t>(1, std::lround(height * scale));
	    preview_settings = *s;
	    preview_settings.width = width;
	    preview_settings.height = height;
	    preview_settings.width_set = preview_settings.height_set = 1;
	    s = &preview_settings;
	}
	const StagedOutput metadata(directory / PREVIEW_PLAN_FILE);
	write_text(metadata.path(), std::to_string(plan.frames.size()) + '\n');
	metadata.publish(false);
    }
    const bool ranged = s->animation.first_frame != 0;
    const size_t first = ranged ? static_cast<size_t>(s->animation.first_frame) : 1;
    const size_t last = ranged ? static_cast<size_t>(s->animation.last_frame) : plan.frames.size();
    if (last > plan.frames.size())
	throw std::runtime_error("frame range exceeds the animation's " + std::to_string(plan.frames.size()) + " frames");
    std::unique_ptr<icv_anim_t, decltype(&icv_anim_destroy)> animation(nullptr, &icv_anim_destroy);
    if (!ranged && !output.empty()) {
	const icv_anim_format_t format = animation_format(bu_vls_addr(s->output_file));
	if (format == ICV_ANIM_UNKNOWN)
	    throw std::runtime_error("animation output must use .png, .apng, .avi, .mjpg, or .gif");
	animation.reset(icv_anim_create(format, static_cast<uint32_t>(width),
	    static_cast<uint32_t>(height), plan.fps));
	if (!animation || icv_anim_set_plays(animation.get(), plan.plays) != 0)
	    throw std::runtime_error("unable to create output animation");
    }

    std::string signature;
    if (!directory.empty()) {
	fs::create_directories(directory);
	if (!s->preview_worker)
	    signature = frame_signature(s, plan, picture_type, width, height);
	if (!s->animation.resume) {
	    for (size_t i = first; i <= last; ++i) {
		if (fs::exists(frame_path(directory, i)))
		    throw std::runtime_error("frame already exists: '" + frame_path(directory, i).string() + "' (use --resume)");
	    }
	}
    }

    const int total = static_cast<int>(plan.frames.size());
    Image first_frame;
    for (size_t i = first - 1; i < last; ++i) {
	if (job.cancelled()) throw std::runtime_error("render cancelled");
	const AnimationFrame &frame = plan.frames[i];
	const fs::path path = directory.empty() ? fs::path() : frame_path(directory, i + 1);
	const std::string provenance = path.empty() ? std::string() : std::to_string(i) + '\n' + signature;
	Image image;
	if (!path.empty() && s->animation.resume) image = read_saved_frame(path, provenance, width, height);
	if (image) {
	    job.log("Reusing frame " + path.string());
	} else {
	    job.log("Rendering frame " + std::to_string(i + 1) + "/" + std::to_string(total));
	    ViewState frame_camera;
	    frame_camera.size = frame.viewsize;
	    frame_camera.perspective = frame.perspective;
	    HMOVE(frame_camera.orientation, frame.orientation.data());
	    VMOVE(frame_camera.eye, frame.eye.data());
	    fs::path records;
	    if (!frame.operations.empty()) {
		records = job.file("frame.anim");
		std::string text;
		for (const auto &operation : frame.operations) text += operation_command(operation) + '\n';
		write_text(records, text);
	    }
	    image = compose_frame(job, s, frame_camera, frame.cut_plane, picture_type, records);
	    if (!path.empty()) {
		const StagedOutput staged_image(path);
		if (icv_write(image.get(), staged_image.path().string().c_str(), BU_MIME_IMAGE_PNG) != 0)
		    throw std::runtime_error("unable to write frame '" + path.string() + "'");
		if (s->preview_worker) {
		    staged_image.publish(false);
		} else {
		    const StagedOutput marker(path.string() + ".rtwizard");
		    write_text(marker.path(), file_digest(staged_image.path()) + '\n' + provenance);
		    staged_image.publish(s->animation.resume != 0);
		    marker.publish(true);
		}
	    }
	}
	if (animation && icv_anim_add_frame(animation.get(), image.get()) != 0)
	    throw std::runtime_error("unable to add output animation frame");
	if (s->use_gui && !ranged && bu_vls_strlen(s->fb_target)) {
	    (void)write_framebuffer(job, s, image.get());
	} else if (s->use_gui && !ranged && i == 0) {
	    first_frame = std::move(image);
	}
	job.progress(static_cast<int>(i + 2 - first), static_cast<int>(last + 1 - first));
	if (callbacks && callbacks->frame && !path.empty())
	    callbacks->frame(callback_data, path.string().c_str(), static_cast<int>(i + 1), total);
    }
    if (job.cancelled()) throw std::runtime_error("render cancelled");
    if (animation) {
	const StagedOutput staged(output);
	if (icv_anim_write(animation.get(), staged.path().string().c_str()) != 0)
	    throw std::runtime_error("unable to write output animation '" + output.string() + "'");
	staged.publish(s->use_gui || s->animation.resume);
    }
    if (first_frame) (void)write_framebuffer(job, s, first_frame.get());
}

static int
preview_cancelled(void *data)
{
    const auto &path = *static_cast<const std::string *>(data);
    return bu_file_exists(path.c_str(), nullptr);
}

} // namespace

struct rtwizard_preview {
    RenderDirectory storage{fs::absolute(fs::temp_directory_path())};
    std::string directory{storage.path().string()};
    bu_process *worker = nullptr;
    std::string diagnostics;
    fs::path output;
    fs::path worker_output;
    std::chrono::steady_clock::time_point cancel_deadline;
    std::future<std::string> save_future;
    std::mutex save_mutex;
    std::atomic_bool save_cancelled{false};
    bool cancelled = false;
    bool published = false;
    bool animated = false;
    int fps = RTWIZARD_ANIMATION_FPS_DEFAULT;
    int plays = 0;
    int ready = 0;
    int total = 0;
    int result = 0;

    void cancel()
    {
	if (cancelled || !worker) return;
	write_text(storage.path() / PREVIEW_CANCEL_FILE, "");
	cancelled = true;
	cancel_deadline = std::chrono::steady_clock::now() + PREVIEW_CANCEL_TIMEOUT;
    }

    ~rtwizard_preview()
    {
	if (save_future.valid()) save_future.wait();
	if (!worker) return;
	try {
	    cancel();
	} catch (const std::exception &error) {
	    bu_log("rtwizard preview: %s\n", error.what());
	}
	(void)stop_process(&worker, PREVIEW_CANCEL_TIMEOUT);
    }
};

extern "C" rtwizard_preview *
rtwizard_preview_start(const rtwizard_settings *s, char picture_type, int full_render,
    char **errmsg)
{
    if (errmsg) *errmsg = nullptr;
    try {
	auto preview = std::make_unique<rtwizard_preview>();
	preview->animated = rtwizard_is_animated(s);
	preview->fps = s->animation_fps;
	preview->plays = s->animation.plays;
	const fs::path spec = preview->storage.path() / "preview.json";
	if (bu_vls_strlen(s->output_file) && (!preview->animated || full_render))
	    preview->output = fs::absolute(bu_vls_addr(s->output_file));
	if (!preview->animated) {
	    preview->worker_output = frame_path(preview->storage.path(), 1);
	    preview->total = 1;
	} else if (full_render) {
	    preview->worker_output = preview->storage.path() /
		("animation" + (preview->output.empty() ? std::string(".apng") :
		preview->output.extension().string()));
	}
	write_text(spec, rtwizard_preview_document(s, picture_type, preview->directory,
	    preview->worker_output.string()));
	const std::string program = executable("rtwizard");
	const std::string filename = spec.string();
	const char *argv[] = {program.c_str(), "--preview-worker", "--render-spec", filename.c_str(), nullptr};
	bu_process_create(&preview->worker, argv, BU_PROCESS_OUT_EQ_ERR | BU_PROCESS_HIDE_WINDOW);
	if (!preview->worker)
	    throw std::runtime_error("unable to start render worker");
	write_text(preview->storage.path() / PREVIEW_WORKER_FILE,
	    std::to_string(bu_process_pid(preview->worker)) + '\n');
	bu_process_file_close(preview->worker, BU_PROCESS_STDIN);
	return preview.release();
    } catch (const std::exception &error) {
	set_error(errmsg, error.what());
	return nullptr;
    }
}

extern "C" int
rtwizard_preview_poll(rtwizard_preview *preview, int *running, int *ready, int *total, char **errmsg)
{
    if (errmsg) *errmsg = nullptr;
    try {
	if (preview->worker) {
	    const int state = wait_for_process(preview->worker, std::chrono::milliseconds(0), &preview->diagnostics);
	    if (state == 1) {
		preview->result = bu_process_wait_n(&preview->worker, 0);
	    } else if (state < 0 || (preview->cancelled && std::chrono::steady_clock::now() >= preview->cancel_deadline)) {
		(void)stop_process(&preview->worker, std::chrono::milliseconds(0));
		preview->result = BRLCAD_ERROR;
	    }
	}
	if (!preview->total) {
	    std::ifstream metadata(preview->storage.path() / PREVIEW_PLAN_FILE);
	    if (metadata) metadata >> preview->total;
	}
	while (preview->ready < preview->total &&
	    fs::exists(frame_path(preview->storage.path(), static_cast<size_t>(preview->ready) + 1)))
	    ++preview->ready;
	*running = preview->worker != nullptr;
	*ready = preview->ready;
	*total = preview->total;
	if (!*running && !preview->cancelled &&
	    (preview->result != 0 || !*total || *ready != *total))
	    throw std::runtime_error(preview->diagnostics.empty() ? "animation render failed" : preview->diagnostics);
	if (!*running && !preview->cancelled && !preview->output.empty() &&
		!preview->published) {
	    if (!fs::is_regular_file(preview->worker_output))
		throw std::runtime_error("render did not produce its output file");
	    if (preview->animated) {
		const StagedOutput staged(preview->output);
		fs::copy_file(preview->worker_output, staged.path(),
		    fs::copy_options::overwrite_existing);
		staged.publish(true);
	    } else {
		Image image(icv_read(preview->worker_output.string().c_str(), BU_MIME_IMAGE_PNG, 0, 0));
		if (!image) throw std::runtime_error("unable to read rendered image");
		write_image_atomic(preview->output, image.get(), true);
	    }
	    preview->published = true;
	}
	return BRLCAD_OK;
    } catch (const std::exception &error) {
	set_error(errmsg, error.what());
	return BRLCAD_ERROR;
    }
}

extern "C" const char *
rtwizard_preview_directory(const rtwizard_preview *preview)
{
    return preview->directory.c_str();
}

extern "C" int
rtwizard_preview_cancel(rtwizard_preview *preview, char **errmsg)
{
    if (errmsg) *errmsg = nullptr;
    try {
	preview->cancel();
	return BRLCAD_OK;
    } catch (const std::exception &error) {
	set_error(errmsg, error.what());
	return BRLCAD_ERROR;
    }
}

extern "C" int
rtwizard_preview_save(rtwizard_preview *preview, const char *filename, char **errmsg)
{
    if (errmsg) *errmsg = nullptr;
    try {
	if (!filename || !filename[0]) throw std::runtime_error("output path is empty");
	if (preview->save_future.valid()) throw std::runtime_error("an output save is already in progress");
	if (preview->worker) throw std::runtime_error("animation rendering is still in progress");
	if (preview->cancelled || preview->result != 0 || !preview->total || preview->ready != preview->total)
	    throw std::runtime_error("rendering did not complete");
	preview->save_cancelled = false;
	const std::string output_name(filename);
	preview->save_future = std::async(std::launch::async, [preview, output_name]() {
	    try {
		auto check_cancelled = [preview]() {
		    if (preview->save_cancelled.load()) throw std::runtime_error("save cancelled");
		};
		auto publish = [preview](const StagedOutput &staged) {
		    const std::lock_guard<std::mutex> lock(preview->save_mutex);
		    if (preview->save_cancelled.load()) throw std::runtime_error("save cancelled");
		    staged.publish(true);
		};
		check_cancelled();
		if (!preview->animated) {
		    Image image(icv_read(preview->worker_output.string().c_str(), BU_MIME_IMAGE_PNG, 0, 0));
		    if (!image) throw std::runtime_error("unable to read rendered image");
		    check_cancelled();
		    const fs::path output = fs::absolute(output_name);
		    const StagedOutput staged(output);
		    if (icv_write(image.get(), staged.path().string().c_str(), BU_MIME_IMAGE_AUTO) != 0)
			throw std::runtime_error("unable to write output image '" + output.string() + "'");
		    publish(staged);
		    return std::string();
		}
		const icv_anim_format_t format = animation_format(output_name.c_str());
		if (format == ICV_ANIM_UNKNOWN)
		    throw std::runtime_error("animation output must use .png, .apng, .avi, .mjpg, or .gif");

		Image first(icv_read(frame_path(preview->storage.path(), 1).string().c_str(),
		    BU_MIME_IMAGE_PNG, 0, 0));
		if (!first) throw std::runtime_error("unable to read the first rendered animation frame");
		std::unique_ptr<icv_anim_t, decltype(&icv_anim_destroy)> animation(
		    icv_anim_create(format, static_cast<uint32_t>(first->width),
			static_cast<uint32_t>(first->height), preview->fps), &icv_anim_destroy);
		if (!animation || icv_anim_set_plays(animation.get(), preview->plays) != 0)
		    throw std::runtime_error("unable to create output animation");
		if (icv_anim_add_frame(animation.get(), first.get()) != 0)
		    throw std::runtime_error("unable to add rendered animation frame 1");
		for (int frame = 2; frame <= preview->total; ++frame) {
		    check_cancelled();
		    Image image(icv_read(frame_path(preview->storage.path(), static_cast<size_t>(frame)).string().c_str(),
			BU_MIME_IMAGE_PNG, 0, 0));
		    if (!image || icv_anim_add_frame(animation.get(), image.get()) != 0)
			throw std::runtime_error("unable to add rendered animation frame " + std::to_string(frame));
		}
		const fs::path output = fs::absolute(output_name);
		const StagedOutput staged(output);
		check_cancelled();
		if (icv_anim_write(animation.get(), staged.path().string().c_str()) != 0)
		    throw std::runtime_error("unable to write output animation '" + output.string() + "'");
		publish(staged);
		return std::string();
	    } catch (const std::exception &error) {
		return std::string(error.what());
	    }
	});
	return BRLCAD_OK;
    } catch (const std::exception &error) {
	set_error(errmsg, error.what());
	return BRLCAD_ERROR;
    }
}

extern "C" int
rtwizard_preview_save_cancel(rtwizard_preview *preview, char **errmsg)
{
    if (errmsg) *errmsg = nullptr;
    if (!preview->save_future.valid()) {
	set_error(errmsg, "no output save is in progress");
	return BRLCAD_ERROR;
    }
    const std::lock_guard<std::mutex> lock(preview->save_mutex);
    preview->save_cancelled = true;
    return BRLCAD_OK;
}

extern "C" int
rtwizard_preview_save_poll(rtwizard_preview *preview, int *running, char **errmsg)
{
    if (errmsg) *errmsg = nullptr;
    if (!running) {
	set_error(errmsg, "invalid save status output");
	return BRLCAD_ERROR;
    }
    if (!preview->save_future.valid()) {
	set_error(errmsg, "no output save is in progress");
	return BRLCAD_ERROR;
    }
    if (preview->save_future.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
	*running = 1;
	return BRLCAD_OK;
    }
    *running = 0;
    const std::string error = preview->save_future.get();
    if (!error.empty()) {
	set_error(errmsg, error);
	return BRLCAD_ERROR;
    }
    return BRLCAD_OK;
}

extern "C" void
rtwizard_preview_destroy(rtwizard_preview *preview)
{
    delete preview;
}

extern "C" int
rtwizard_temp_cleanup(int *removed, int *active, int *failed, char **errmsg)
{
    if (errmsg) *errmsg = nullptr;
    if (!removed || !active || !failed) {
	set_error(errmsg, "invalid temporary render cleanup counters");
	return BRLCAD_ERROR;
    }
    *removed = *active = *failed = 0;
    try {
	const std::string prefix = ".rtwizard-";
	std::error_code iterator_error;
	fs::directory_iterator entries(fs::absolute(fs::temp_directory_path()), iterator_error);
	if (iterator_error)
	    throw fs::filesystem_error("unable to inspect temporary render directory",
		fs::temp_directory_path(), iterator_error);
	for (const fs::directory_entry &entry : entries) {
	    std::error_code status_error;
	    const fs::file_status status = entry.symlink_status(status_error);
	    if (status_error || !fs::is_directory(status)) continue;
	    const std::string name = entry.path().filename().string();
	    if (name.rfind(prefix, 0) != 0) continue;
	    const size_t separator = name.find('-', prefix.size());
	    if (separator == std::string::npos || separator == prefix.size()) continue;
	    const std::string text = name.substr(prefix.size(), separator - prefix.size());
	    if (!std::all_of(text.begin(), text.end(), [](unsigned char c) { return std::isdigit(c); }))
		continue;
	    long long owner = 0;
	    try {
		owner = std::stoll(text);
	    } catch (const std::exception &) {
		continue;
	    }
	    if (owner <= 0 || owner > std::numeric_limits<int>::max()) continue;
	    if (bu_pid_alive(static_cast<int>(owner))) {
		++*active;
		continue;
	    }
	    std::ifstream worker_file(entry.path() / PREVIEW_WORKER_FILE);
	    long long worker = 0;
	    if (worker_file >> worker && worker > 0 && worker <= std::numeric_limits<int>::max() &&
		bu_pid_alive(static_cast<int>(worker))) {
		++*active;
		continue;
	    }
	    std::error_code remove_error;
	    fs::remove_all(entry.path(), remove_error);
	    if (remove_error) {
		++*failed;
	    } else {
		++*removed;
	    }
	}
	return BRLCAD_OK;
    } catch (const std::exception &error) {
	set_error(errmsg, error.what());
	return BRLCAD_ERROR;
    }
}

extern "C" int
rtwizard_fbserv_start(char *target, size_t target_size, int width, int height,
    const char *device, int port, char **errmsg)
{
    if (errmsg) *errmsg = nullptr;
    if (!target || !target_size || width <= 0 || height <= 0 || !device || !device[0]) {
        set_error(errmsg, "invalid framebuffer server settings");
        return BRLCAD_ERROR;
    }

    std::lock_guard<std::mutex> server_lock(gui_framebuffer_server_mutex);
    try {
        std::string connection;
        std::vector<std::string> command = {executable("fbserv"), "-A", "-w",
            std::to_string(width), "-n", std::to_string(height)};

        stop_gui_framebuffer_server();
        gui_framebuffer_server.token = framebuffer_token();
        if (port >= 0) {
            connection = std::to_string(port);
            command.insert(command.end(), {"-p", connection});
        } else {
            char ipc_addr[512] = {0};
            if (pkg_ipc_addr(ipc_addr, sizeof(ipc_addr), "rtwizard-gui-fbserv") == 0) {
                connection = std::string("ipc:") + ipc_addr;
                command.insert(command.end(), {"-I", ipc_addr});
            } else {
                connection = std::to_string(RTWIZARD_DEFAULT_FB_PORT);
                command.insert(command.end(), {"-p", connection});
            }
        }
        command.insert(command.end(), {"-F", device});

        std::vector<const char *> argv;
        for (const std::string &argument : command) argv.push_back(argument.c_str());
        argv.push_back(nullptr);
        const bool use_tls = connection.rfind("ipc:", 0) != 0 && getenv("FBSERV_TLS");
        const FramebufferPinFile pin_file(use_tls);
        std::vector<std::string> env_storage = {
            "FBSERV_TOKEN=" + gui_framebuffer_server.token
        };
        if (use_tls) {
            env_storage.push_back("FBSERV_TLS_PIN_FILE=" + pin_file.path().string());
        }
        std::vector<const char *> env_overrides;
        for (const std::string &entry : env_storage) env_overrides.push_back(entry.c_str());
        env_overrides.push_back(nullptr);
        struct bu_process_create_info create_info = {};
        create_info.opts = BU_PROCESS_OUT_EQ_ERR;
        create_info.env_overrides = env_overrides.data();
        bu_process_create_ex(&gui_framebuffer_server.process, argv.data(), &create_info);
        if (!gui_framebuffer_server.process) {
            gui_framebuffer_server.token.clear();
            throw std::runtime_error("unable to start framebuffer server");
        }
        bu_process_file_close(gui_framebuffer_server.process, BU_PROCESS_STDIN);
        if (use_tls) {
            gui_framebuffer_server.tls_pin = wait_for_tls_pin(pin_file.path(),
                gui_framebuffer_server.process);
            if (gui_framebuffer_server.tls_pin.empty())
                throw std::runtime_error("unable to establish framebuffer TLS identity");
        }
        gui_framebuffer_server.connection = connection;
        if (bu_strlcpy(target, connection.c_str(), target_size) >= target_size)
            throw std::runtime_error("framebuffer target exceeds the available buffer");
        return BRLCAD_OK;
    } catch (const std::exception &error) {
        stop_gui_framebuffer_server();
        set_error(errmsg, error.what());
        return BRLCAD_ERROR;
    }
}

extern "C" void
rtwizard_fbserv_stop(void)
{
    std::lock_guard<std::mutex> server_lock(gui_framebuffer_server_mutex);
    stop_gui_framebuffer_server();
}

extern "C" int
rtwizard_render(const rtwizard_settings *settings, char picture_type, const rtwizard_render_callbacks *callbacks, void *callback_data, char **errmsg)
{
    if (errmsg) *errmsg = nullptr;
    if (!settings || settings->magic != RTWIZARD_MAGIC) {
        set_error(errmsg, "invalid rtwizard settings");
        return BRLCAD_ERROR;
    }
    try {
	const char *preset = bu_vls_addr(settings->animation_preset);
	if (preset[0] && !BU_STR_EQUAL(preset, "cut") && !BU_STR_EQUAL(preset, "orbit") &&
	    !BU_STR_EQUAL(preset, "turntable"))
	    throw std::runtime_error("animation preset must be cut, orbit, or turntable");
	if (settings->animation.duration < 0.0 || !std::isfinite(settings->animation.duration) ||
	    settings->animation.plays < 0 || settings->animation.cyclic < -1 || settings->animation.cyclic > 1)
	    throw std::runtime_error("invalid animation timing");
	if (settings->animation.resume && (!rtwizard_is_animated(settings) || !bu_vls_strlen(settings->frame_dir)))
	    throw std::runtime_error("--resume requires an animation and a frame directory");
	if (settings->animation.first_frame && (!rtwizard_is_animated(settings) ||
	    !bu_vls_strlen(settings->frame_dir) || bu_vls_strlen(settings->save_view_keyframe)))
	    throw std::runtime_error("--frame-range requires an animation and a frame directory");
	if (bu_vls_strlen(settings->frame_dir) && !rtwizard_is_animated(settings))
	    throw std::runtime_error("--frame-dir requires an animation");
	const rtwizard_render_callbacks preview_callbacks = {nullptr, nullptr, nullptr, preview_cancelled};
	std::string cancel_path;
	if (settings->preview_worker) {
	    const bool animated = rtwizard_is_animated(settings);
	    if (settings->animation.resume || settings->animation.first_frame || settings->use_gui ||
		(animated && !bu_vls_strlen(settings->frame_dir)) ||
		(!animated && (!bu_vls_strlen(settings->output_file) || bu_vls_strlen(settings->frame_dir))))
		throw std::runtime_error("invalid render preview request");
	    const fs::path storage = animated ? fs::path(bu_vls_addr(settings->frame_dir)) :
		fs::path(bu_vls_addr(settings->output_file)).parent_path();
	    cancel_path = (storage / PREVIEW_CANCEL_FILE).string();
	    callbacks = &preview_callbacks;
	    callback_data = &cancel_path;
	}
	const fs::path scratch = settings->preview_worker ?
	    fs::path(cancel_path).parent_path() : fs::temp_directory_path();
        JobContext job(callbacks, callback_data, bu_vls_addr(settings->log_file),
	    bu_vls_addr(settings->pid_file), settings->verbose != 0, scratch);
	if (job.cancelled()) throw std::runtime_error("render cancelled");
        Database database(db_open(bu_vls_addr(settings->input_file), DB_OPEN_READONLY));
        if (!database || db_dirbuild(database.get()) < 0) throw std::runtime_error("unable to open geometry database '" + std::string(bu_vls_addr(settings->input_file)) + "'");
        ViewState view = resolve_view(settings, picture_type);
        if (bu_vls_strlen(settings->save_view_keyframe)) {
	    const fs::path path(bu_vls_addr(settings->save_view_keyframe));
	    const bool exists = fs::exists(path);
	    const StagedOutput staged(path);
	    write_text(staged.path(), rtwizard_keyframe_document(settings, frame_view(view), database->dbi_local2base));
	    staged.publish(exists);
        } else if (rtwizard_is_animated(settings)) {
            render_animation(job, settings, view, database.get(), picture_type, callbacks, callback_data);
        } else {
            Image image = compose_frame(job, settings, view, std::string(), picture_type);
            if (bu_vls_strlen(settings->output_file))
                write_image_atomic(bu_vls_addr(settings->output_file), image.get(), settings->use_gui != 0);
            (void)write_framebuffer(job, settings, image.get());
            job.progress(1, 1);
            if (callbacks && callbacks->frame && bu_vls_strlen(settings->output_file)) callbacks->frame(callback_data, bu_vls_addr(settings->output_file), 1, 1);
        }
        return BRLCAD_OK;
    } catch (const std::exception &error) {
        set_error(errmsg, error.what());
        return BRLCAD_ERROR;
    }
}

/*
 * Local Variables:
 * mode: C++
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
