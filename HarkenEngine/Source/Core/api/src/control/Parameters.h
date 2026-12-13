#pragma once

#include <harken/Harken.h>

namespace harken_api::Parameters {
VnResult QueryVariableTicket(const VnVariableTicketQueryDescV1* desc,
                                VnVariableTicketQueryResultV1* out);
VnResult QueryVariable(const VnVariableQueryDescV1* desc,
                          VnVariableQueryResultV1* out);
VnResult QueryAbiVersion(VnAbiVersionInfo* out);
VnResult QueryPackFormatVersion(VnPackFormatVersionInfo* out);
VnResult QueryVariableCatalog(VnVariableCatalogInfoV1* out);
VnResult SetValue(VnVariableId variableId, float value);
VnResult SetEmitterValue(VnEmitterHandle handle, VnVariableId variableId, float value);
VnResult SetValueByLabelId(VnVariableId variableId, VnObjectId labelId,
                   VnEmitterHandle emitter);
VnResult SetValues(const VnVariableBatchDescV1* desc, VnVariableTicketV1* outTicket);
VnResult ResetValues(const VnVariableBatchDescV1* desc, VnVariableTicketV1* outTicket);
VnResult SetEmitterValues(VnEmitterHandle emitter, const VnVariableBatchDescV1* desc,
                             VnVariableTicketV1* outTicket);
} // namespace harken_api::Parameters
