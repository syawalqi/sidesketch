#pragma once
#include "visual.h"
#include <libxml/tree.h>
JsonNode *svg_native(xmlNode *root, VisualColor current_color, GError **error);
