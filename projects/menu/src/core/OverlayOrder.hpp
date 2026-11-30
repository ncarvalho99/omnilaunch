#pragma once

#include <memory>

namespace overlay {
// The layer may defer child mutations while it is traversing its widgets.
// Remove and add are deliberately kept together and in order.
template <typename Layer, typename Widget>
void raise(Layer* layer, const std::shared_ptr<Widget>& widget) {
    if (!layer || !widget) return;
    layer->removeChild(widget.get());
    layer->addChild(widget);
}
}
