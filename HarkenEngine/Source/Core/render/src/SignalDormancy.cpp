#include "harken/render/SignalRenderPlan.h"

#include <atomic>

namespace harken {

void SignalRenderPlan::PrepareActivityObservation() {
    std::array<ActivitySnapshot, 3> snapshots;
    for (std::size_t i = 0; i < snapshots.size(); ++i) {
        activityBuffers_[i].resize(nodes_.size());
        snapshots[i].nodes = activityBuffers_[i].data();
    }
    activitySnapshot_.Initialize(snapshots);
}

bool SignalRenderPlan::CaptureActivityObservation(ActivityObservation& out) const noexcept {
    try {
        out.nodes.resize(nodes_.size());
        const bool copied = activitySnapshot_.CaptureWith([&](const ActivitySnapshot& snapshot) noexcept {
            out.publication = snapshot.publication;
            out.history = snapshot.history;
            out.mutation = snapshot.mutation;
            out.blockSequence = snapshot.blockSequence;
            std::copy_n(snapshot.nodes, out.nodes.size(), out.nodes.begin());
        });
        return copied && out.publication == publicationIdentity_ && out.blockSequence != 0;
    } catch (...) { return false; }
}

bool SignalRenderPlan::NodeRecoveryReady(std::uint32_t index) const noexcept {
    const auto& node = nodes_[index];
    if (open_ || !committed_ || node.physicalMember || !node.processed) return false;
    if (node.source != UINT32_MAX) {
        const auto* pcm = exchange_.Source(exchange_.m_readBank, node.source);
        for (std::size_t i = 0; i < exchange_.m_planeSamples; ++i)
            if (std::bit_cast<std::uint32_t>(pcm[i]) != 0) return false;
    }
    if (node.target != UINT32_MAX) {
        DuckingDormantState state;
        if (!node.dormantInputsQuiet || !node.receiver.CaptureDormantState(format_.channels,
                exchange_.HasTargetInput(node.target), node.dormantFeedback,
                node.dormantSlope, node.dormantBoundMain, state)) return false;
    }
    return true;
}

void SignalRenderPlan::PublishActivityObservation() noexcept {
    auto& snapshot = activitySnapshot_.BeginWrite();
    snapshot.publication = publicationIdentity_;
    snapshot.history = historyRevision_;
    snapshot.mutation = activityMutation_;
    snapshot.blockSequence = current_.epoch == UINT64_MAX ? 0 : current_.epoch + 1;
    for (std::uint32_t i = 0; i < nodes_.size(); ++i)
        snapshot.nodes[i].ready = (nodes_[i].source != UINT32_MAX || nodes_[i].target != UINT32_MAX) &&
            historyRevision_ != UINT64_MAX && activityMutation_ != UINT64_MAX && NodeRecoveryReady(i);
    for (std::uint32_t i = 0; i < relations_.size(); ++i) {
        const auto& send = exchange_.m_connections[i];
        const auto& gain = send.gain;
        if (!send.DetectorSilent() || gain.remainingFrames != 0 || !std::isfinite(gain.current) || !std::isfinite(gain.target)) {
            snapshot.nodes[relations_[i].source].ready = false;
            snapshot.nodes[relations_[i].target].ready = false;
        }
    }
    for (std::uint32_t i = 0; i < nodes_.size(); ++i) {
        auto& next = snapshot.nodes[i];
        const auto& prior = nodes_[i].activity;
        // A fixed point first observed at block end does not prove that the
        // preceding recovery interval was already quiet.
        next.quietFrames = next.ready && prior.ready
            ? (current_.frames > UINT64_MAX - prior.quietFrames ? UINT64_MAX : prior.quietFrames + current_.frames)
            : 0;
        nodes_[i].activity = next;
    }
    activitySnapshot_.EndWrite();
}

struct SignalRenderPlan::DormantState {
    struct Node {
        SignalRenderNodeInput definition;
        std::vector<SignalMemberProof> membership;
        std::uint32_t prior = UINT32_MAX, source = UINT32_MAX;
        bool receiver = false;
        DuckingDormantState saved;
    };
    struct Connection {
        std::uint32_t prior = UINT32_MAX, source = UINT32_MAX, target = UINT32_MAX;
        VnObjectId id{};
        float level = 1;
        OutputGain gain;
        bool hasPrevious = false;
    };
    SignalBlockFormat format;
    std::uint64_t sourcePublication = 0, sleepPublication = 0, content = 0, world = 0;
    std::vector<Node> nodes;
    std::vector<Connection> connections;
    // Only audio writes the payload, once. The control owner can read after
    // the sleep ACK; queued wakes use this independent publication fence.
    std::uint64_t historyRevision = 0;
    std::uint64_t observedHistory = 0, observedMutation = 0, observedBlock = 0;
    bool sleepProof = false;
    std::atomic<bool> captured{false};

    std::vector<std::uint8_t> Project(const SignalRenderPlan& next, const Continuity* live = nullptr,
                                      DormantRestore* restore = nullptr) const {
        struct Component {
            std::uint32_t parent;
            bool touched = false, compatible = true;
        };
        std::vector<Component> groups(nodes.size());
        for (std::uint32_t i = 0; i < nodes.size(); ++i) groups[i].parent = i;
        const auto root = [&](std::uint32_t i) {
            while (groups[i].parent != i) {
                groups[i].parent = groups[groups[i].parent].parent;
                i = groups[i].parent;
            }
            return i;
        };
        for (const auto& edge : connections) {
            const auto a = root(edge.source), b = root(edge.target);
            if (a != b) groups[b].parent = a;
        }
        const auto sameProof = [](const SignalMemberProof& a, const SignalMemberProof& b) {
            return a.stableId == b.stableId && a.propertyFingerprint == b.propertyFingerprint &&
                SameDefinitionSource(a.source, b.source);
        };
        std::vector<std::uint32_t> savedFor(next.nodes_.size(), UINT32_MAX);
        for (std::uint32_t i = 0; i < nodes.size(); ++i) {
            const auto& saved = nodes[i];
            const auto& old = saved.definition;
            auto& group = groups[root(i)];
            bool found = false;
            for (std::uint32_t j = 0; j < next.nodes_.size(); ++j) {
                const auto& node = next.nodes_[j];
                if (node.kind != old.kind || node.stableId != old.stableId) continue;
                group.touched = true;
                if (found || savedFor[j] != UINT32_MAX || node.stableId == VnObjectId{} ||
                    node.busId != old.busId || node.busGeneration != old.busGeneration ||
                    saved.receiver != (node.target != UINT32_MAX) ||
                    (live && live->nodes[j] != UINT32_MAX)) group.compatible = false;
                found = true;
                savedFor[j] = i;
                if (!restore || !group.compatible) continue;
                for (const auto& proof : next.membership_)
                    if (proof.node == j && std::none_of(saved.membership.begin(), saved.membership.end(),
                        [&](const auto& other) { return sameProof(proof, other); })) group.compatible = false;
                for (const auto& proof : saved.membership)
                    if (std::none_of(next.membership_.begin(), next.membership_.end(),
                        [&](const auto& other) { return other.node == j && sameProof(proof, other); }))
                        group.compatible = false;
            }
            if (!found) group.compatible = false;
        }
        std::vector<std::uint32_t> edgeFor(connections.size(), UINT32_MAX);
        for (std::uint32_t i = 0; i < next.relations_.size(); ++i) {
            const auto& edge = next.relations_[i];
            const auto source = savedFor[edge.source], target = savedFor[edge.target];
            bool matched = false;
            for (std::uint32_t j = 0; j < connections.size(); ++j) {
                const auto& saved = connections[j];
                if (edge.stableId == VnObjectId{} || saved.id != edge.stableId) continue;
                auto& group = groups[root(saved.source)];
                group.touched = true;
                if (saved.source != source || saved.target != target || edgeFor[j] != UINT32_MAX ||
                    (live && live->connections[i] != UINT32_MAX)) {
                    group.compatible = false;
                    continue;
                }
                matched = true;
                edgeFor[j] = i;
            }
            if (!matched) {
                if (source != UINT32_MAX) groups[root(source)].compatible = false;
                if (target != UINT32_MAX) groups[root(target)].compatible = false;
            }
        }
        if (restore) {
            for (std::uint32_t j = 0; j < connections.size(); ++j)
                if (edgeFor[j] == UINT32_MAX) groups[root(connections[j].source)].compatible = false;
            for (std::uint32_t j = 0; j < savedFor.size(); ++j) {
                const auto i = savedFor[j];
                if (i != UINT32_MAX && nodes[i].receiver && groups[root(i)].compatible)
                    restore->receivers[j] = i;
            }
            for (std::uint32_t j = 0; j < connections.size(); ++j)
                if (groups[root(connections[j].source)].compatible) restore->connections[edgeFor[j]] = j;
        }
        std::vector<std::uint8_t> consumed(nodes.size());
        for (std::uint32_t i = 0; i < nodes.size(); ++i) consumed[i] = groups[root(i)].touched;
        return consumed;
    }
};

std::shared_ptr<SignalRenderPlan::DormantState> SignalRenderPlan::PrepareDormantState(
    const SignalRenderPlan& previous) const noexcept {
    if (publicationIdentity_ == 0 || adopted_ || open_ || committed_ ||
        !SameContinuityDomain(previous)) return {};
    const Continuity* mapping = nullptr;
    for (const auto& candidate : continuity_)
        if (candidate.identity == previous.publicationIdentity_) mapping = &candidate;
    if (mapping == nullptr || mapping->identity == 0) return {};
    try {
        auto result = std::make_shared<DormantState>();
        result->format = format_;
        result->sourcePublication = previous.publicationIdentity_;
        result->sleepPublication = publicationIdentity_;
        result->content = contentIdentity_;
        result->world = worldIdentity_;
        std::vector<std::uint8_t> retained(previous.nodes_.size());
        std::vector<std::uint32_t> cold(previous.nodes_.size(), UINT32_MAX);
        for (std::size_t i = 0; i < nodes_.size(); ++i)
            for (std::size_t j = 0; j < previous.nodes_.size(); ++j)
                if (SameNodeDefinition(i, previous, j)) { retained[j] = 1; break; }
        for (std::uint32_t i = 0; i < previous.nodes_.size(); ++i) {
            const auto& old = previous.nodes_[i];
            if (retained[i] || (old.source == UINT32_MAX && old.target == UINT32_MAX)) continue;
            DormantState::Node node;
            node.definition = previous.NodeDefinition(i);
            node.prior = i;
            node.source = old.source;
            node.receiver = old.target != UINT32_MAX;
            for (const auto& proof : previous.membership_)
                if (proof.node == i) node.membership.push_back(proof);
            cold[i] = static_cast<std::uint32_t>(result->nodes.size());
            result->nodes.push_back(std::move(node));
        }
        for (std::uint32_t i = 0; i < previous.relations_.size(); ++i) {
            if (std::find(mapping->connections.begin(), mapping->connections.end(), i) !=
                mapping->connections.end()) continue;
            const auto& old = previous.relations_[i];
            // Activity cannot turn a connected-zero input into no input.
            if (retained[old.source] || retained[old.target] ||
                cold[old.source] == UINT32_MAX || cold[old.target] == UINT32_MAX) return {};
            DormantState::Connection connection;
            connection.prior = i;
            connection.source = cold[old.source];
            connection.target = cold[old.target];
            connection.id = old.stableId;
            connection.level = old.level;
            result->connections.push_back(connection);
        }
        return result;
    } catch (...) { return {}; }
}

bool SignalRenderPlan::PrepareSleepObservation(const SignalRenderPlan& previous,
    DormantState& state, std::uint64_t& blockSequence, bool& removesNodes) const noexcept {
    removesNodes = !state.nodes.empty();
    if (!removesNodes) return true;
    if (state.sourcePublication != previous.publicationIdentity_ || state.sleepPublication != publicationIdentity_)
        return false;
    ActivityObservation observation;
    if (!previous.CaptureActivityObservation(observation) ||
        (blockSequence != 0 && observation.blockSequence != blockSequence) ||
        observation.history == UINT64_MAX || observation.mutation == UINT64_MAX) return false;
    for (const auto& node : state.nodes)
        if (node.prior >= observation.nodes.size() || !observation.nodes[node.prior].ready ||
            observation.nodes[node.prior].quietFrames < format_.sampleRate / 2) return false;
    blockSequence = observation.blockSequence;
    state.observedHistory = observation.history;
    state.observedMutation = observation.mutation;
    state.observedBlock = observation.blockSequence;
    state.sleepProof = true;
    return true;
}

bool SignalRenderPlan::ValidateSleepObservation(const SignalRenderPlan& previous,
    const DormantState& state) const noexcept {
    if (state.nodes.empty()) return true;
    if (!state.sleepProof || previous.open_ || !previous.committed_ ||
        state.sourcePublication != previous.publicationIdentity_ || state.sleepPublication != publicationIdentity_ ||
        state.observedHistory != previous.historyRevision_ || state.observedMutation != previous.activityMutation_ ||
        previous.previous_.epoch == UINT64_MAX || previous.previous_.epoch + 1 < state.observedBlock) return false;
    for (const auto& node : state.nodes)
        if (node.prior >= previous.nodes_.size() || !previous.nodes_[node.prior].activity.ready ||
            previous.nodes_[node.prior].activity.quietFrames < format_.sampleRate / 2 ||
            !previous.NodeRecoveryReady(node.prior)) return false;
    return true;
}

bool SignalRenderPlan::CaptureDormantState(SignalRenderPlan& previous,
    DormantState& state) const noexcept {
    if (state.captured.load(std::memory_order_acquire) || open_ || committed_ || adopted_ ||
        state.sleepPublication != publicationIdentity_ ||
        state.sourcePublication != previous.publicationIdentity_ ||
        previous.open_ || !previous.committed_ || !previous.exchange_.m_committed ||
        previous.historyRevision_ == UINT64_MAX) return false;
    for (auto& saved : state.nodes) {
        if (saved.prior >= previous.nodes_.size()) return false;
        const auto& old = previous.nodes_[saved.prior];
        if (saved.source != UINT32_MAX) {
            if (saved.source >= previous.exchange_.m_sources) return false;
            const auto* pcm = previous.exchange_.Source(previous.exchange_.m_readBank, saved.source);
            for (std::size_t i = 0; i < previous.exchange_.m_planeSamples; ++i)
                if (std::bit_cast<std::uint32_t>(pcm[i]) != 0) return false;
        }
        if (saved.receiver && (!old.processed || !old.dormantInputsQuiet ||
            !old.receiver.CaptureDormantState(format_.channels,
                previous.exchange_.HasTargetInput(old.target), old.dormantFeedback,
                old.dormantSlope, old.dormantBoundMain, saved.saved))) return false;
    }
    for (auto& saved : state.connections) {
        if (saved.prior >= previous.exchange_.m_connections.size()) return false;
        const auto& old = previous.exchange_.m_connections[saved.prior];
        // Sleeping sends store no detector history. Signed cancellation
        // alone cannot prove that their independent detectors have settled.
        if (!old.DetectorSilent() || old.gain.remainingFrames != 0 || !std::isfinite(old.gain.current) ||
            !std::isfinite(old.gain.target)) return false;
        saved.gain = old.gain;
        saved.hasPrevious = old.hasPrevious;
    }
    state.historyRevision = previous.historyRevision_;
    state.captured.store(true, std::memory_order_release);
    return true;
}

bool SignalRenderPlan::PrepareDormantContinuity(const SignalRenderPlan& previous,
    std::shared_ptr<const DormantState> state) noexcept {
    if (!state || adopted_ || open_ || committed_ || state->content != contentIdentity_ ||
        state->world != worldIdentity_ || state->format.channels != format_.channels ||
        state->format.capacityFrames != format_.capacityFrames ||
        state->format.sampleRate != format_.sampleRate || state->format.layout != format_.layout) return false;
    const Continuity* mapping = nullptr;
    for (const auto& candidate : continuity_)
        if (candidate.identity != 0 && candidate.identity == previous.publicationIdentity_) mapping = &candidate;
    if (mapping == nullptr) return false;
    try {
        DormantRestore restore;
        restore.predecessor = previous.publicationIdentity_;
        restore.receivers.assign(nodes_.size(), UINT32_MAX);
        restore.connections.assign(relations_.size(), UINT32_MAX);
        state->Project(*this, mapping, &restore);
        for (const auto& existing : dormantRestores_) {
            if (existing.predecessor != restore.predecessor) continue;
            for (std::size_t i = 0; i < nodes_.size(); ++i)
                if (restore.receivers[i] != UINT32_MAX && existing.receivers[i] != UINT32_MAX) return false;
            for (std::size_t i = 0; i < relations_.size(); ++i)
                if (restore.connections[i] != UINT32_MAX && existing.connections[i] != UINT32_MAX) return false;
        }
        if (std::all_of(restore.receivers.begin(), restore.receivers.end(),
                [](auto row) { return row == UINT32_MAX; }) &&
            std::all_of(restore.connections.begin(), restore.connections.end(),
                [](auto row) { return row == UINT32_MAX; })) return true;
        restore.state = std::move(state);
        dormantRestores_.push_back(std::move(restore));
        return true;
    } catch (...) { return false; }
}

bool SignalRenderPlan::PruneDormantState(std::shared_ptr<const DormantState> state,
    std::shared_ptr<const DormantState>& remaining) const noexcept {
    if (!state || !state->captured.load(std::memory_order_acquire)) return false;
    if (state->content != contentIdentity_ || state->world != worldIdentity_ ||
        state->format.channels != format_.channels || state->format.sampleRate != format_.sampleRate ||
        state->format.capacityFrames != format_.capacityFrames || state->format.layout != format_.layout) {
        remaining.reset();
        return true;
    }
    try {
        std::vector<std::uint32_t> remap(state->nodes.size(), UINT32_MAX);
        std::uint32_t kept = 0;
        const auto consumed = state->Project(*this);
        for (std::uint32_t i = 0; i < consumed.size(); ++i)
            if (!consumed[i]) remap[i] = kept++;
        if (kept == 0) { remaining.reset(); return true; }
        if (kept == state->nodes.size()) { remaining = std::move(state); return true; }
        auto next = std::make_shared<DormantState>();
        next->format = state->format;
        next->sourcePublication = state->sourcePublication;
        next->sleepPublication = state->sleepPublication;
        next->content = state->content;
        next->world = state->world;
        next->historyRevision = state->historyRevision;
        next->nodes.reserve(kept);
        for (std::uint32_t i = 0; i < remap.size(); ++i)
            if (remap[i] != UINT32_MAX) next->nodes.push_back(state->nodes[i]);
        for (auto connection : state->connections) {
            const auto source = remap[connection.source], target = remap[connection.target];
            // A wake must preserve each formal connected component as a whole.
            if ((source == UINT32_MAX) != (target == UINT32_MAX)) return false;
            if (source == UINT32_MAX) continue;
            connection.source = source;
            connection.target = target;
            next->connections.push_back(connection);
        }
        next->captured.store(true, std::memory_order_release);
        remaining = std::move(next);
        return true;
    } catch (...) { return false; }
}

bool SignalRenderPlan::AdoptContinuityFrom(SignalRenderPlan& previous) noexcept {
    if (&previous == this || adopted_ || open_ || committed_ || previous.open_) return false;
    const Continuity* mapping = nullptr;
    for (const auto& candidate : continuity_)
        if (candidate.identity != 0 && candidate.identity == previous.publicationIdentity_) mapping = &candidate;
    if (mapping == nullptr || mapping->receivers.size() != nodes_.size()) return false;
    for (auto receiver : mapping->receivers)
        if (receiver != UINT32_MAX && receiver >= previous.nodes_.size()) return false;
    // Validate every cold restore before moving any live exchange state.
    for (const auto& restore : dormantRestores_) {
        if (restore.predecessor != previous.publicationIdentity_) continue;
        const auto& state = *restore.state;
        if (!state.captured.load(std::memory_order_acquire)) return false;
        for (auto receiver : restore.receivers) {
            if (receiver == UINT32_MAX) continue;
            if (receiver >= state.nodes.size() || !state.nodes[receiver].receiver ||
                state.nodes[receiver].saved.channels != format_.channels ||
                state.nodes[receiver].saved.sampleRate != format_.sampleRate) return false;
        }
        for (auto connection : restore.connections)
            if (connection != UINT32_MAX && connection >= state.connections.size()) return false;
    }
    if (mapping->exchangeContinuous) exchange_.Swap(previous.exchange_);
    else if (!exchange_.AdoptMappedContinuityFrom(previous.exchange_, mapping->sources, mapping->connections))
        return false;
    for (std::size_t i = 0; i < mapping->nodes.size(); ++i) {
        const auto prior = mapping->nodes[i];
        if (prior != UINT32_MAX && nodes_[i].attackMs == previous.nodes_[prior].attackMs &&
            nodes_[i].releaseMs == previous.nodes_[prior].releaseMs)
            nodes_[i].activity = previous.nodes_[prior].activity;
    }
    for (std::size_t i = 0; i < mapping->receivers.size(); ++i)
        if (mapping->receivers[i] != UINT32_MAX)
            nodes_[i].receiver.AdoptStateFrom(previous.nodes_[mapping->receivers[i]].receiver);
    for (std::uint32_t i = 0; i < relations_.size(); ++i) {
        const auto prior = mapping->exchangeContinuous ? i : mapping->connections[i];
        // The connection map proves the same send and both endpoint IDs.
        // A whole-exchange swap never changes the number of inputs.
        if (!mapping->exchangeContinuous && prior != UINT32_MAX) {
            auto& target = nodes_[relations_[i].target];
            auto& send = exchange_.m_connections[i];
            const auto& old = previous.exchange_.m_connections[prior];
            // Only the first promotion needs the receiver detector. Once
            // independent, the exchange migrates energy and baseline together.
            if (!old.independentImpact && send.independentImpact)
                target.receiver.ExportSingleSendDetector(send.energy, send.baseline);
        }
        if (prior == UINT32_MAX || relations_[i].level != previous.relations_[prior].level) {
            nodes_[relations_[i].source].activity = {};
            nodes_[relations_[i].target].activity = {};
        }
        if (prior != UINT32_MAX && relations_[i].level != previous.relations_[prior].level) {
            const bool changed = exchange_.SetLevel(i, relations_[i].level, updateRampFrames_);
            assert(changed); (void)changed;
        }
    }
    for (const auto& restore : dormantRestores_) {
        if (restore.predecessor != previous.publicationIdentity_) continue;
        const auto& state = *restore.state;
        const bool historyValid = state.historyRevision != UINT64_MAX &&
            state.historyRevision == previous.historyRevision_;
        for (std::uint32_t i = 0; i < restore.receivers.size(); ++i) {
            if (restore.receivers[i] == UINT32_MAX) continue;
            if (!historyValid) { nodes_[i].receiver.Reset(); continue; }
            const bool restored = nodes_[i].receiver.RestoreDormantState(state.nodes[restore.receivers[i]].saved);
            assert(restored); (void)restored;
        }
        for (std::uint32_t i = 0; i < restore.connections.size(); ++i) {
            if (restore.connections[i] == UINT32_MAX) continue;
            const auto& saved = state.connections[restore.connections[i]];
            auto& next = exchange_.m_connections[i];
            next.gain = saved.gain;
            next.hasPrevious = saved.hasPrevious;
            if (relations_[i].level != saved.level) {
                const bool changed = exchange_.SetLevel(i, relations_[i].level, updateRampFrames_);
                assert(changed); (void)changed;
            }
        }
    }
    // A reset while sleeping invalidates receiver history, not connection gain.
    // The current clock always comes from the actual live predecessor.
    historyRevision_ = previous.historyRevision_;
    previous_ = previous.previous_;
    committed_ = previous.committed_;
    adopted_ = true;
    return true;
}

} // namespace harken
