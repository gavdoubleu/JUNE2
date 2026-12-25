#pragma once

// A world split across the test's MPI ranks: person i lives on rank i % size.
// Only for tests run under mpirun.

#ifdef USE_MPI

#include <mpi.h>

#include <memory>

#include "core/config.h"
#include "core/world_state.h"
#include "parallel/domain_manager.h"
#include "simulation/follow_rules/follow_exchange.h"

namespace june::follow_fixtures {

inline int worldRank() {
  int rank = 0;
  MPI_Comm_rank(MPI_COMM_WORLD, &rank);
  return rank;
}
inline int worldSize() {
  int size = 1;
  MPI_Comm_size(MPI_COMM_WORLD, &size);
  return size;
}
inline int rankOf(PersonId person) { return person % worldSize(); }
inline bool isMine(PersonId person) { return rankOf(person) == worldRank(); }

// Knows which rank each of people 0 to num_people - 1 lives on. Must outlive
// the exchanges it makes.
class SplitRanks {
 public:
  explicit SplitRanks(PersonId num_people) : domain_manager_(world_, config_) {
    domain_manager_.setMPI(worldRank(), worldSize());
    for (PersonId i = 0; i < num_people; ++i)
      domain_manager_.setPersonRank(i, rankOf(i));
  }
  SplitRanks(const SplitRanks&) = delete;
  SplitRanks& operator=(const SplitRanks&) = delete;

  std::unique_ptr<FollowExchange> exchange() {
    return makeFollowExchange(&domain_manager_);
  }

 private:
  WorldState world_;  // the domain manager needs one; ownership does not
  const Config config_;
  DomainManager domain_manager_;
};

}  // namespace june::follow_fixtures

#endif  // USE_MPI
