#pragma once

#include <memory>
#include <vector>

#include "simulation/encounters/coordinated_encounter_types.h"

namespace june {

class DomainManager;

// How a day's negotiation crosses ranks. Each call is collective under MPI:
// every rank makes it, in the same order, even with nothing to send.
class EncounterExchange {
 public:
  virtual ~EncounterExchange() = default;

  // This rank's proposals in; the proposals whose invitee lives here out.
  virtual std::vector<EncounterProposal> proposals(
      const std::vector<EncounterProposal>& local) = 0;

  // This rank's replies in; the replies to hosts that live here out.
  virtual std::vector<EncounterReply> replies(
      std::vector<EncounterReply> local) = 0;

  // The encounters this rank hosts in; the encounters hosted on other ranks
  // that have a participant here out.
  virtual std::vector<CoordinatedEncounter> remoteFinalised(
      const std::vector<CoordinatedEncounter>& hosted) = 0;
};

// One rank holds everyone: proposals and replies come straight back, and no
// encounter is hosted elsewhere.
class SerialEncounterExchange : public EncounterExchange {
 public:
  std::vector<EncounterProposal> proposals(
      const std::vector<EncounterProposal>& local) override;
  std::vector<EncounterReply> replies(
      std::vector<EncounterReply> local) override;
  std::vector<CoordinatedEncounter> remoteFinalised(
      const std::vector<CoordinatedEncounter>& hosted) override;
};

// Serial without a domain manager (or without MPI), else the MPI exchange
// over it. The domain manager must outlive the result.
std::unique_ptr<EncounterExchange> makeEncounterExchange(
    DomainManager* domain_mgr);

}  // namespace june
