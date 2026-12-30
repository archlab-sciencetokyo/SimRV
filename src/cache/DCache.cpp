/**
 * @file DCache.cpp
 * @brief Level-1 Data Cache implementation.
 */
#include "simrv/cache/DCache.hpp"

#include <cstring>

namespace simrv::cache {

auto DCache::handle_probe(const simrv::memory::TlChannelB& req, simrv::memory::TlChannelC& resp,
                          std::array<simrv::xlen::Byte, kLineBytes>& dirty_data) -> bool {
    const auto target_state = simrv::memory::mesi_for(req.cap);
    const simrv::xlen::PhysAddr line_base =
        req.address & ~(static_cast<simrv::xlen::Address>(line_mask()));
    const auto old_state = line_state(line_base);
    if (old_state != simrv::memory::MesiState::Invalid &&
        probe_line(line_base, target_state, &dirty_data)) {
        resp.opcode = old_state == simrv::memory::MesiState::Modified
                          ? simrv::memory::TlOpcodeC::ProbeAckData
                          : simrv::memory::TlOpcodeC::ProbeAck;
        resp.address = line_base;
        resp.report = simrv::memory::report_for(old_state, req.cap);
        return true;
    }
    resp.opcode = simrv::memory::TlOpcodeC::ProbeAck;
    resp.address = line_base;
    resp.report = simrv::memory::TlReport::NtoN;
    return false;
}

}  // namespace simrv::cache
