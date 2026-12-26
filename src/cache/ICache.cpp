/**
 * @file ICache.cpp
 * @brief Level-1 Instruction Cache implementation.
 */
#include "simrv/cache/ICache.hpp"

namespace simrv::cache {

auto ICache::handle_probe(const simrv::memory::TlChannelB& req, simrv::memory::TlChannelC& resp)
    -> bool {
    const simrv::xlen::PhysAddr line_base =
        req.address & ~(static_cast<simrv::xlen::Address>(line_mask()));
    const auto old_state = line_state(line_base);
    resp.opcode = simrv::memory::TlOpcodeC::ProbeAck;
    resp.address = line_base;
    resp.report = simrv::memory::TlReport::NtoN;
    if (old_state == simrv::memory::MesiState::Invalid) return false;
    resp.report = simrv::memory::report_for(old_state, req.cap);
    (void)probe_line(line_base, simrv::memory::mesi_for(req.cap));
    return true;
}

}  // namespace simrv::cache
