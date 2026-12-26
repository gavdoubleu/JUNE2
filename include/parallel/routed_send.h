#pragma once

#ifdef USE_MPI

#include <mpi.h>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "parallel/mpi_utils.h"

namespace june::mpi_utils {

// Checks that per-rank byte counts fit in int (MPI_Alltoallv uses int counts).
// On failure prints context and calls MPI_Abort.
inline void checkByteOverflow(const std::vector<int>& counts, int wire_size,
                              int rank, const char* tag) {
  const int64_t int_max = std::numeric_limits<int>::max();
  int64_t running = 0;
  for (size_t r = 0; r < counts.size(); ++r) {
    int64_t bytes = static_cast<int64_t>(counts[r]) * wire_size;
    if (counts[r] < 0 || bytes > int_max) {
      std::cerr << "[Rank " << rank << "] FATAL: " << tag
                << " byte-count overflow: counts[" << r << "]=" << counts[r]
                << " * wire_size=" << wire_size << " = " << bytes
                << " (int max " << int_max << ")" << std::endl;
      MPI_Abort(MPI_COMM_WORLD, 101);
    }
    running += bytes;
    if (running > int_max) {
      std::cerr << "[Rank " << rank << "] FATAL: " << tag
                << " cumulative byte total overflows int at rank " << r
                << " (running=" << running << ")" << std::endl;
      MPI_Abort(MPI_COMM_WORLD, 102);
    }
  }
}

// Sends each record to the rank route_fn names for it, and gives back the
// records meant for this rank: its own first, then those of the other ranks in
// rank order, each rank's in the order it held them. Collective.
// route_fn is called once for each record, in order.
//
// pack_fn / unpack_fn own the byte format of a record, wire_size bytes long;
// kind names the records in error messages. Received records are not checked
// here: test_mpi_routed_send and test_mpi_encounter_wire guard the wire.
//
// Throws, before anything is sent, if route_fn names no rank. Only the ranks
// holding such a record throw, so the caller must let it end the run: the other
// ranks are left waiting in the send.
template <typename T, typename Pack, typename Unpack, typename Route>
void exchangeRoutedRecords(const std::vector<T>& local_records,
                           std::vector<T>& records_for_this_rank, int rank,
                           int num_ranks, int wire_size, const char* kind,
                           Pack pack_fn, Unpack unpack_fn, Route route_fn) {
  std::vector<std::vector<T>> per_rank(num_ranks);
  for (const auto& rec : local_records) {
    const int target = route_fn(rec);
    if (target < 0 || target >= num_ranks) {
      throw std::runtime_error(std::string(kind) + " routed to rank " +
                               std::to_string(target) + ", but there are " +
                               std::to_string(num_ranks) + " ranks");
    }
    per_rank[target].push_back(rec);
  }

  records_for_this_rank = std::move(per_rank[rank]);

  std::vector<int> send_counts(num_ranks, 0);
  for (int r = 0; r < num_ranks; ++r) {
    send_counts[r] = static_cast<int>(per_rank[r].size());
  }
  send_counts[rank] = 0;  // Don't send to self

  std::string send_tag = std::string(kind) + " send";
  checkByteOverflow(send_counts, wire_size, rank, send_tag.c_str());

  std::vector<int> recv_counts(num_ranks, 0);
  MPI_Alltoall(send_counts.data(), 1, MPI_INT, recv_counts.data(), 1, MPI_INT,
               MPI_COMM_WORLD);

  std::string recv_tag = std::string(kind) + " recv";
  checkByteOverflow(recv_counts, wire_size, rank, recv_tag.c_str());

  std::vector<int> sd, rd;
  int total_send, total_recv;
  computeDisplacements(send_counts, sd, total_send, wire_size);
  computeDisplacements(recv_counts, rd, total_recv, wire_size);

  std::vector<char> sbuf(total_send);
  std::vector<char> rbuf(total_recv);

  for (int r = 0; r < num_ranks; ++r) {
    if (r == rank) continue;
    char* ptr = sbuf.data() + sd[r];
    for (const auto& rec : per_rank[r]) ptr = pack_fn(ptr, rec);
  }

  std::vector<int> sc(num_ranks), rc(num_ranks);
  for (int i = 0; i < num_ranks; ++i) {
    sc[i] = send_counts[i] * wire_size;
    rc[i] = recv_counts[i] * wire_size;
  }
  MPI_Alltoallv(sbuf.data(), sc.data(), sd.data(), MPI_BYTE, rbuf.data(),
                rc.data(), rd.data(), MPI_BYTE, MPI_COMM_WORLD);

  for (int r = 0; r < num_ranks; ++r) {
    if (r == rank) continue;
    const char* ptr = rbuf.data() + rd[r];
    for (int i = 0; i < recv_counts[r]; ++i) {
      T rec;
      ptr = unpack_fn(ptr, rec);
      records_for_this_rank.push_back(rec);
    }
  }
}

}  // namespace june::mpi_utils

#endif  // USE_MPI
