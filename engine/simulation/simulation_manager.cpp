#include "engine/simulation/simulation_manager.hpp"

namespace engine::simulation {

SimulationManager::SimulationManager() : queue_(EventQueue::kDefaultInitialCapacity) {}

void SimulationManager::initialize(const SimulationConfig& config) {
    config_ = config;
    queue_.clear();
    queue_.reserve(config_.initial_event_capacity);
    rng_.reset(config_.rng_seed);

    clock_.reset(config_.start_date);
    clock_.set_time_scale(config_.time_scale);
    clock_.set_paused(config_.start_paused);

    state_ = SimulationState{};
    state_.epoch = config_.start_date;
    state_.current_time = 0;
    state_.time_scale = config_.time_scale;
    state_.paused = config_.start_paused;
    state_.rng_seed = config_.rng_seed;
    state_.rng_state = rng_.get_state();
    state_.calendar_markers_enabled = config_.enable_calendar_markers;

    if (config_.enable_calendar_markers) {
        ensure_calendar_markers();
    }
}

void SimulationManager::reset() {
    initialize(config_);
}

void SimulationManager::set_time_scale(double world_seconds_per_real_second) noexcept {
    clock_.set_time_scale(world_seconds_per_real_second);
    state_.time_scale = clock_.time_scale();
}

EventId SimulationManager::schedule_event(
    WorldTime trigger_time,
    EventType type,
    std::uint16_t subsystem_id,
    std::int32_t priority,
    std::uint64_t payload_a,
    std::int64_t payload_b,
    const char* label) {
    if (trigger_time < clock_.current_time() || type == EventType::Invalid) {
        ++state_.events_rejected;
        return kInvalidEventId;
    }

    SimulationEvent ev = {};
    ev.id = state_.next_event_id++;
    ev.trigger_time = trigger_time;
    ev.priority = priority;
    ev.sequence = state_.next_sequence++;
    ev.type = type;
    ev.subsystem_id = subsystem_id;
    ev.payload_a = payload_a;
    ev.payload_b = payload_b;
    ev.set_label((label != nullptr) ? label : event_type_name(type));

    if (!queue_.push(ev)) {
        ++state_.events_rejected;
        return kInvalidEventId;
    }
    return ev.id;
}

EventId SimulationManager::schedule_in(
    std::int64_t delay_seconds,
    EventType type,
    std::uint16_t subsystem_id,
    std::int32_t priority,
    std::uint64_t payload_a,
    std::int64_t payload_b,
    const char* label) {
    if (delay_seconds < 0) {
        ++state_.events_rejected;
        return kInvalidEventId;
    }
    return schedule_event(
        clock_.current_time() + delay_seconds,
        type,
        subsystem_id,
        priority,
        payload_a,
        payload_b,
        label);
}

bool SimulationManager::cancel_event(EventId id) noexcept {
    if (queue_.cancel(id)) {
        ++state_.events_cancelled;
        return true;
    }
    return false;
}

void SimulationManager::upcoming_events(
    std::vector<SimulationEvent>& out,
    std::size_t max_count) const {
    queue_.peek_upcoming(out, max_count);
}

std::uint64_t SimulationManager::update(double real_delta_seconds) {
    // Zero-cost fast path when paused: never touches queue or subsystems.
    if (clock_.is_paused()) {
        return 0;
    }
    const WorldTime prev_time = clock_.current_time();
    const std::int64_t elapsed_world = clock_.advance_real_seconds(real_delta_seconds);
    if (elapsed_world <= 0) {
        return 0;
    }
    const WorldTime target_time = prev_time + elapsed_world;
    return process_due_events(target_time, TickReason::RealTime, elapsed_world);
}

std::uint64_t SimulationManager::advance_by_seconds(
    std::int64_t world_seconds,
    TickReason reason) {
    if (world_seconds <= 0) {
        return 0;
    }
    const WorldTime prev_time = clock_.current_time();
    clock_.advance_world_seconds(world_seconds);
    const WorldTime target_time = prev_time + world_seconds;
    return process_due_events(target_time, reason, world_seconds);
}

std::uint64_t SimulationManager::advance_to(WorldTime target_time, TickReason reason) {
    const WorldTime now = clock_.current_time();
    if (target_time <= now) {
        return 0;
    }
    return advance_by_seconds(target_time - now, reason);
}

std::uint64_t SimulationManager::advance_offline(
    const IExternalClock& external_clock,
    std::int64_t max_catchup_seconds) {
    const std::int64_t now_unix = external_clock.current_unix_seconds();
    const std::int64_t delta = compute_offline_delta(
        state_.last_external_timestamp,
        now_unix,
        max_catchup_seconds);
    state_.last_external_timestamp = now_unix;
    if (delta <= 0) {
        return 0;
    }
    return advance_by_seconds(delta, TickReason::OfflineCatchUp);
}

std::uint64_t SimulationManager::process_due_events(
    WorldTime target_time,
    TickReason reason,
    std::int64_t total_delta) {
    std::uint64_t processed_this_call = 0;
    std::uint32_t limit = config_.max_events_per_update;

    while (!queue_.empty()) {
        const SimulationEvent* next = queue_.peek();
        if (next == nullptr || next->trigger_time > target_time) {
            break;
        }
        if (limit > 0U && processed_this_call >= static_cast<std::uint64_t>(limit)) {
            break;
        }

        SimulationEvent ev = {};
        if (!queue_.pop(ev)) {
            break;
        }

        const WorldTime prev_event_time = state_.current_time;
        const std::int64_t step_dt =
            (ev.trigger_time >= prev_event_time) ? (ev.trigger_time - prev_event_time) : 0;

        // Place logical time at the exact event trigger timestamp before dispatching.
        state_.current_time = ev.trigger_time;
        clock_.set_time_preserve_fraction(ev.trigger_time);
        ++state_.tick_count;
        ++state_.events_processed;
        ++processed_this_call;

        SimulationTick tick = {};
        tick.tick_index = state_.tick_count;
        tick.world_time = ev.trigger_time;
        tick.delta_seconds = step_dt;
        tick.date = time_to_date(ev.trigger_time, state_.epoch);
        tick.reason = reason;
        tick.rng = &rng_;

        scheduler_.dispatch_event(ev, tick);
        state_.rng_state = rng_.get_state();
        state_.record_executed(ev);
        state_.update_checksum(ev, state_.rng_state.state);

        // Self-reschedule neutral calendar infrastructure markers only when enabled.
        if (state_.calendar_markers_enabled) {
            if (ev.type == EventType::HourlyMarker || ev.type == EventType::DailyMarker) {
                schedule_next_calendar_marker(ev.type, ev.trigger_time);
            }
        }
    }

    // Finally snap world time cleanly to target_time (when not capped by max_events_per_update).
    if (limit == 0U || processed_this_call < static_cast<std::uint64_t>(limit)) {
        state_.current_time = target_time;
        clock_.set_time_preserve_fraction(target_time);
    }

    SimulationTick done_tick = {};
    done_tick.tick_index = state_.tick_count;
    done_tick.world_time = state_.current_time;
    done_tick.delta_seconds = total_delta;
    done_tick.date = time_to_date(state_.current_time, state_.epoch);
    done_tick.reason = reason;
    done_tick.rng = &rng_;
    scheduler_.notify_time_advanced(done_tick);

    return processed_this_call;
}

void SimulationManager::schedule_next_calendar_marker(EventType type, WorldTime from_time) {
    if (type == EventType::HourlyMarker) {
        const WorldTime next_hour = ((from_time / kSecondsPerHour) + 1) * kSecondsPerHour;
        schedule_event(next_hour, EventType::HourlyMarker, kSystemSubsystemId, 100, 0, 0, "PULSO HORA");
    } else if (type == EventType::DailyMarker) {
        const WorldTime next_day = ((from_time / kSecondsPerDay) + 1) * kSecondsPerDay;
        schedule_event(next_day, EventType::DailyMarker, kSystemSubsystemId, 90, 0, 0, "PULSO DÍA");
    }
}

void SimulationManager::ensure_calendar_markers() {
    schedule_next_calendar_marker(EventType::HourlyMarker, state_.current_time);
    schedule_next_calendar_marker(EventType::DailyMarker, state_.current_time);
}

SimulationState SimulationManager::capture_state() const {
    SimulationState snapshot = state_;
    snapshot.current_time = clock_.current_time();
    snapshot.time_scale = clock_.time_scale();
    snapshot.paused = clock_.is_paused();
    snapshot.rng_state = rng_.get_state();
    queue_.export_sorted(snapshot.pending_events);
    return snapshot;
}

bool SimulationManager::restore_state(const SimulationState& snapshot) {
    if (snapshot.current_time < 0) {
        return false;
    }
    clock_.reset(snapshot.epoch);
    clock_.set_time(snapshot.current_time);
    clock_.set_time_scale(snapshot.time_scale);
    clock_.set_paused(snapshot.paused);

    rng_.set_state(snapshot.rng_state);
    state_ = snapshot;
    state_.pending_events.clear();

    queue_.clear();
    queue_.reserve(config_.initial_event_capacity);
    for (const SimulationEvent& ev : snapshot.pending_events) {
        if (!queue_.push(ev)) {
            return false;
        }
    }
    return true;
}

} // namespace engine::simulation
