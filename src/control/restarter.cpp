#include "control/restarter.h"

#include "config/kept_file.h"
#include "config/settings_file.h"
#include "core/file.h"
#include "core/process.h"
#include "core/text.h"

#include <exception>
#include <utility>

namespace tto {

namespace {

constexpr Nanos kProgramTime = 2 * kSec;
constexpr Nanos kPatience = 5 * kSec;

}

Restarter::Restarter(std::string config_path, std::string exe, Worker& files, std::function<void()> done)
    : config_path_(std::move(config_path)), exe_(std::move(exe)), files_(files), done_(std::move(done)) {}

Status Restarter::check(const Plan& plan, const std::string& config_path, const std::string& exe) {
    auto fresh = load_config(config_path);
    if (!fresh) return err("at a restart its config file would be refused (" + fresh.error() + ")");
    const std::string& settings_path = fresh->paths.settings;
    Overrides over;
    if (settings_path != plan.settings_path) {
        if (plan.save)
            return err("paths.settings in " + config_path + " is " + (settings_path.empty() ? std::string("empty") : settings_path) +
                       " by now, and this would be saved to " + plan.settings_path +
                       ", where the next start does not look: restart touch-to-osc first, then send it again");
        over = load_settings(*fresh).overrides;
    } else if (!plan.settings.empty()) {
        if (auto s = parse_settings(plan.settings, plan.settings_path, *fresh)) over = std::move(s->overrides);
    }
    const Address to = apply_overrides(*fresh, over).osc.listen;
    if (std::string p = listen_problem_after(plan.held, to); !p.empty())
        return err("at a restart it would listen on UDP " + to.text() + ", which cannot be used (" + p + ")" +
                   (to == fresh->osc.listen ? ": change osc.listen in " + config_path : std::string()));
    if (exe.empty()) return {};
    auto run = run_program(exe, {"--check-config=" + config_path}, kProgramTime);
    if (!run) return err("the program it would restart, " + exe + ", could not check " + config_path + ": " + run.error());
    if (run->code == 0 || run->code == kCheckSettingsRefused) return {};
    const std::string said = printable(run->out.substr(0, run->out.find('\n')));
    return err("the installed version (" + exe + ") would not start with " + config_path + (said.empty() ? "" : ": " + said));
}

Restarter::Outcome Restarter::work(Job& job, const Plan& plan, const std::string& config_path, const std::string& exe) {
    Outcome out{check(plan, config_path, exe), false};
    if (!out.status || !plan.save) return out;
    {
        std::lock_guard<std::mutex> lock(job.m);
        if (job.given_up) return out;
        job.saving = true;
    }
    out.touched_settings = true;
    Status saved = plan.settings.empty() ? remove_file_durable(plan.settings_path) : write_file_atomic(plan.settings_path, plan.settings);
    if (!saved) out.status = err("saving it to " + plan.settings_path + " failed (" + saved.error() + ")" + where_it_can_write(saved), saved.code());
    return out;
}

Status Restarter::begin(Plan plan, Nanos now) {
    if (const Nanos wait = budget_.wait(now))
        return err("touch-to-osc was asked to restart 10 times in a few minutes and takes the next restart in " + std::to_string((wait + kSec - 1) / kSec) +
                   " s (every restart cancels the touches in progress): send it again then");
    budget_.take(now);
    auto job = std::make_shared<Job>();
    if (!files_.add([job, plan = std::move(plan), config = config_path_, exe = exe_, done = done_] {
            Outcome out;
            try {
                out = work(*job, plan, config, exe);
            } catch (const std::exception& e) {
                out = {err(std::string("internal error: ") + e.what()), plan.save};
            }
            {
                std::lock_guard<std::mutex> lock(job->m);
                job->outcome = std::move(out);
            }
            done();
        }))
        return err("touch-to-osc is out of threads: try it again in a moment");
    job_ = std::move(job);
    give_up_at_ = now + kPatience;
    return {};
}

std::optional<Restarter::Outcome> Restarter::outcome(Nanos now) {
    if (!job_) return std::nullopt;
    std::optional<Outcome> out;
    {
        std::lock_guard<std::mutex> lock(job_->m);
        out = std::move(job_->outcome);
    }
    if (!out && now >= give_up_at_)
        return Outcome{err("the checks before a restart did not finish in time (the disk is slow or stuck, or the machine is overloaded)"), give_up()};
    if (out) job_.reset();
    return out;
}

bool Restarter::give_up() {
    const auto job = std::exchange(job_, nullptr);
    if (!job) return false;
    std::lock_guard<std::mutex> lock(job->m);
    job->given_up = true;
    return job->saving;
}

}
