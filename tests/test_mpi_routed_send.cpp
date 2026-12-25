// MPI tests of the routed send: each record reaches the rank it is routed to,
// and a record routed to no rank stops the send.
//
// Run with 2 or more ranks:
//   mpirun -np 4 ./test_mpi_routed_send

#define DOCTEST_CONFIG_IMPLEMENT  // custom main so we can wrap MPI
                                  // init/finalize
#include "doctest.h"

#ifdef USE_MPI
#include <mpi.h>

#include <cstdint>
#include <stdexcept>
#include <vector>

#include "parallel/routed_send.h"
#include "parallel/wire_record.h"

namespace {

struct Parcel {
  int32_t target;
  int32_t sender;
  int32_t index;
  double weight;

  bool operator==(const Parcel&) const = default;
};

constexpr auto kParcelWire = june::wire_record::makeWireRecord(
    &Parcel::target, &Parcel::sender, &Parcel::index, &Parcel::weight);

struct Ranks {
  int rank, size;
  Ranks() {
    MPI_Comm_rank(MPI_COMM_WORLD, &rank);
    MPI_Comm_size(MPI_COMM_WORLD, &size);
  }
};

std::vector<Parcel> sendToTargets(const std::vector<Parcel>& local,
                                  const Ranks& ranks) {
  std::vector<Parcel> received;
  june::mpi_utils::exchangeRoutedRecords(
      local, received, ranks.rank, ranks.size, kParcelWire.size(), "parcel",
      [](char* ptr, const Parcel& parcel) {
        return kParcelWire.pack(ptr, parcel);
      },
      [](const char* ptr, Parcel& parcel) {
        return kParcelWire.unpack(ptr, parcel);
      },
      [](const Parcel& parcel) { return parcel.target; });
  return received;
}

// A different number for every pair of ranks, and none for some.
int parcelCount(int sender, int target) { return (3 * sender + target) % 5; }

Parcel makeParcel(int sender, int target, int index) {
  return {target, sender, index, sender + target / 8.0 + index / 1024.0};
}

// Everything one rank sends, with the targets interleaved.
std::vector<Parcel> parcelsFrom(int sender, int num_ranks) {
  std::vector<Parcel> parcels;
  for (int index = 0; index < 5; ++index)
    for (int target = 0; target < num_ranks; ++target)
      if (index < parcelCount(sender, target))
        parcels.push_back(makeParcel(sender, target, index));
  return parcels;
}

// This rank's own first, then the others' in rank order.
std::vector<Parcel> parcelsFor(int target, int num_ranks) {
  std::vector<Parcel> parcels;
  const auto append_from = [&](int sender) {
    for (int index = 0; index < parcelCount(sender, target); ++index)
      parcels.push_back(makeParcel(sender, target, index));
  };
  append_from(target);
  for (int sender = 0; sender < num_ranks; ++sender)
    if (sender != target) append_from(sender);
  return parcels;
}

}  // namespace

TEST_CASE("routed send: every record reaches the rank it is routed to") {
  const Ranks ranks;
  REQUIRE(ranks.size >= 2);
  const auto received =
      sendToTargets(parcelsFrom(ranks.rank, ranks.size), ranks);
  CHECK(received == parcelsFor(ranks.rank, ranks.size));
}

TEST_CASE("routed send: no records on any rank") {
  const Ranks ranks;
  CHECK(sendToTargets({}, ranks).empty());
}

TEST_CASE("routed send: only one rank has records") {
  const Ranks ranks;
  const int sender = ranks.size - 1;
  std::vector<Parcel> local;
  if (ranks.rank == sender) local = {makeParcel(sender, 0, 0)};

  const auto received = sendToTargets(local, ranks);

  if (ranks.rank == 0)
    CHECK(received == std::vector<Parcel>{makeParcel(sender, 0, 0)});
  else
    CHECK(received.empty());
}

// Every rank holds a bad record, so all of them throw and none is left waiting.
// The send that follows shows that nothing went out first.
TEST_CASE("routed send: a record routed to no rank throws before sending") {
  const Ranks ranks;
  for (const int no_rank : {-1, ranks.size}) {
    CAPTURE(no_rank);
    const int neighbour = (ranks.rank + 1) % ranks.size;
    const std::vector<Parcel> local = {makeParcel(ranks.rank, neighbour, 0),
                                       makeParcel(ranks.rank, no_rank, 1)};
    CHECK_THROWS_AS(sendToTargets(local, ranks), std::runtime_error);

    CHECK(sendToTargets(parcelsFrom(ranks.rank, ranks.size), ranks) ==
          parcelsFor(ranks.rank, ranks.size));
  }
}

#endif  // USE_MPI

// ---------------------------------------------------------------------------
// Custom main: wrap MPI init/finalize around doctest
// ---------------------------------------------------------------------------
int main(int argc, char** argv) {
#ifdef USE_MPI
  MPI_Init(&argc, &argv);
#endif

  doctest::Context ctx;
  ctx.applyCommandLine(argc, argv);
  int result = ctx.run();

#ifdef USE_MPI
  MPI_Finalize();
#endif
  return result;
}
