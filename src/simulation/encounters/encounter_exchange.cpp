#include "simulation/encounters/encounter_exchange.h"

#include <utility>

#ifdef USE_MPI
#include "parallel/domain_manager.h"
#endif

namespace june {

std::vector<EncounterProposal> SerialEncounterExchange::proposals(
    const std::vector<EncounterProposal>& local) {
  return local;
}

std::vector<EncounterReply> SerialEncounterExchange::replies(
    std::vector<EncounterReply> local) {
  return local;
}

std::vector<CoordinatedEncounter> SerialEncounterExchange::remoteFinalised(
    const std::vector<CoordinatedEncounter>&) {
  return {};
}

#ifdef USE_MPI
namespace {

class MpiEncounterExchange : public EncounterExchange {
 public:
  explicit MpiEncounterExchange(DomainManager& domain_mgr)
      : domain_mgr_(domain_mgr) {}

  std::vector<EncounterProposal> proposals(
      const std::vector<EncounterProposal>& local) override {
    std::vector<EncounterProposal> for_this_rank;
    domain_mgr_.exchangeEncounterProposals(local, for_this_rank);
    return for_this_rank;
  }

  std::vector<EncounterReply> replies(
      std::vector<EncounterReply> local) override {
    std::vector<EncounterReply> for_this_rank;
    domain_mgr_.exchangeEncounterReplies(local, for_this_rank);
    return for_this_rank;
  }

  std::vector<CoordinatedEncounter> remoteFinalised(
      const std::vector<CoordinatedEncounter>& hosted) override {
    std::vector<CoordinatedEncounter> for_this_rank;
    domain_mgr_.exchangeFinalizedEncounters(hosted, for_this_rank);
    return for_this_rank;
  }

 private:
  DomainManager& domain_mgr_;
};

}  // namespace
#endif

std::unique_ptr<EncounterExchange> makeEncounterExchange(
    DomainManager* domain_mgr) {
#ifdef USE_MPI
  if (domain_mgr) return std::make_unique<MpiEncounterExchange>(*domain_mgr);
#else
  (void)domain_mgr;
#endif
  return std::make_unique<SerialEncounterExchange>();
}

}  // namespace june
