#include "core/encounter_plan.h"

#include <stdexcept>

namespace june {

EncounterPlan::EncounterPlan(std::vector<EncounterType> types,
                             std::vector<PlannedGroup> groups)
    : types_(std::move(types)), groups_(std::move(groups)) {
  for (size_t index = 0; index < types_.size(); ++index) {
    const EncounterType& type = types_[index];
    int16_t& slot = index_by_type_id_[type.type_id];
    if (slot >= 0)
      throw std::runtime_error("encounter plan: types '" +
                               types_[static_cast<size_t>(slot)].name +
                               "' and '" + type.name + "' share type id " +
                               std::to_string(type.type_id));
    slot = static_cast<int16_t>(index);

    if (type.visit_hop && type.visit_hop->schedule_idx >= 0) {
      const auto hop = static_cast<size_t>(type.visit_hop->schedule_idx);
      if (is_visit_schedule_.size() <= hop) is_visit_schedule_.resize(hop + 1);
      is_visit_schedule_[hop] = true;
    }
  }
}

std::vector<VirtualEncounterMatrix> EncounterPlan::virtualMatrices() const {
  std::vector<VirtualEncounterMatrix> matrices;
  for (const EncounterType& type : types_) {
    if (type.is_virtual)
      matrices.push_back({type.type_id, type.virtual_matrix_name});
  }
  return matrices;
}

}  // namespace june
