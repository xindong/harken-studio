#pragma once

#include <harken/Harken.h>

namespace harken_api::BindingCommands {
VnResult RegisterBinding(VnBindingId bindingId, const VnBindingDesc* desc);
VnResult UnregisterBinding(VnBindingId bindingId);
VnResult ReplaceBinding(VnBindingId bindingId, const VnBindingDesc* desc);
VnResult AttachBinding(VnBindingId bindingId,
                          const VnBindingAttachDesc* desc);
VnResult DetachBinding(VnBindingId bindingId,
                          const VnBindingAttachDesc* desc);
VnResult ApplyVoiceBinding(VnVoiceHandle handle, VnBindingId bindingId);
VnResult ClearVoiceBinding(VnVoiceHandle handle, VnBindingId bindingId);
} // namespace harken_api::BindingCommands
