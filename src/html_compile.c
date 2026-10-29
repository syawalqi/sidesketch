/* native-1: bounded, one-shot HTML/CSS to editable native objects. No GTK or
 * network initialization. The editor supplies its logical font-map DPI. */
#include "svg.h"
#include "text.h"
#include <json-glib/json-glib.h>
#include <libxml/HTMLparser.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#define SOURCE_MAX 65536u
#define OUTPUT_MAX (256u * 1024)
typedef struct {
  char *selector, *css;
  int specificity;
  long line;
} Rule;
typedef struct {
  double w, h, pad, margin, gap, font, line_height, border;
  gboolean percent, row, flex, hidden, bold, grow;
  const char *fill, *color, *stroke, *family, *align, *items, *justify;
  double radius, opacity;
  gboolean ellipse;
  JsonNode *gradient;
} Style;
typedef struct Box {
  xmlNode *node;
  Style style;
  char *key, *text;
  JsonNode *vector;
  GPtrArray *children;
  double x, y, w, h;
} Box;
static GPtrArray *rules, *strings;
static GHashTable *ids;
static GStringChunk *values;
static GHashTable *families;
static PangoLayout *measure;
static JsonArray *objects;
static double dpi;
static char page_hash[17];
static guint nodes;
static gboolean native2;
static GHashTable *gradients;
static void die(xmlNode *n, const char *what) {
  g_printerr("%s line %ld <%s>: %s\n", native2 ? "native-2" : "native-1",
             n ? xmlGetLineNo(n) : 1, n ? (char *)n->name : "source", what);
  exit(2);
}
static char *keep(const char *s) {
  char *r = g_strdup(s);
  g_ptr_array_add(strings, r);
  return r;
}
static const char *atom(const char *s) {
  return g_string_chunk_insert_const(values, s);
}
static gboolean installed_family(const char *name) {
  if (!g_ascii_strcasecmp(name, "Sans") || !g_ascii_strcasecmp(name, "Serif") ||
      !g_ascii_strcasecmp(name, "Monospace"))
    return TRUE;
  if (!families) {
    families = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    PangoFontFamily **list = NULL;
    int count = 0;
    pango_font_map_list_families(pango_cairo_font_map_get_default(), &list,
                                 &count);
    for (int i = 0; i < count; i++)
      g_hash_table_add(
          families, g_utf8_casefold(pango_font_family_get_name(list[i]), -1));
    g_free(list);
  }
  char *key = g_utf8_casefold(name, -1);
  gboolean found = g_hash_table_contains(families, key);
  g_free(key);
  return found;
}
static gboolean rgb(const char *s) {
  if (strlen(s) != 7 || *s != '#')
    return FALSE;
  for (int i = 1; i < 7; i++)
    if (!g_ascii_isxdigit(s[i]))
      return FALSE;
  return TRUE;
}
static double length(xmlNode *n, const char *s, gboolean percent) {
  char *end;
  double v = g_ascii_strtod(s, &end);
  if (end == s || !isfinite(v) || v < 0 || v > 10000 ||
      (*end && strcmp(end, "px") && !(percent && !strcmp(end, "%"))))
    die(n, "Expected a finite nonnegative px length (width also accepts %)");
  if (!*end && v != 0)
    die(n, "Nonzero lengths need px or % units");
  return v;
}
static void declaration(xmlNode *n, Style *s, const char *key, const char *v) {
  if (!strcmp(key, "width")) {
    s->w = !strcmp(v, "auto") ? 0 : length(n, v, TRUE);
    s->percent = g_str_has_suffix(v, "%");
  } else if (!strcmp(key, "height"))
    s->h = !strcmp(v, "auto") ? 0 : length(n, v, FALSE);
  else if (!strcmp(key, "padding"))
    s->pad = length(n, v, FALSE);
  else if (!strcmp(key, "margin"))
    s->margin = length(n, v, FALSE);
  else if (!strcmp(key, "gap"))
    s->gap = length(n, v, FALSE);
  else if (!strcmp(key, "font-size"))
    s->font = length(n, v, FALSE);
  else if (!strcmp(key, "line-height")) {
    char *end;
    s->line_height = g_ascii_strtod(v, &end);
    if (*end || !isfinite(s->line_height) || s->line_height < .5 ||
        s->line_height > 4)
      die(n, "line-height must be a unitless value from 0.5 to 4");
  } else if (!strcmp(key, "font-weight")) {
    if (strcmp(v, "normal") && strcmp(v, "400") && strcmp(v, "bold") &&
        strcmp(v, "700"))
      die(n, "font-weight supports normal/400/bold/700");
    s->bold = !strcmp(v, "bold") || !strcmp(v, "700");
  } else if (!strcmp(key, "font-family")) {
    char *family = keep(v);
    gsize len = strlen(family);
    if (len > 1 && ((*family == '\'' && family[len - 1] == '\'') ||
                    (*family == '\"' && family[len - 1] == '\"'))) {
      family[len - 1] = 0;
      family++;
    }
    if (!*family || strlen(family) > 128 || strpbrk(family, ",;()"))
      die(n, "font-family needs one installed family or sans-serif");
    s->family = !strcmp(family, "sans-serif") ? "Sans" : atom(family);
    if (!installed_family(s->family))
      die(n, "font-family is not installed; use Sans or an installed family");
  } else if (!strcmp(key, "text-align")) {
    if (strcmp(v, "left") && strcmp(v, "center") && strcmp(v, "right"))
      die(n, "Unsupported text-align");
    s->align = atom(v);
  } else if (!strcmp(key, "color")) {
    if (!rgb(v))
      die(n, "color requires #RRGGBB");
    s->color = atom(v);
  } else if (!strcmp(key, "background") || !strcmp(key, "background-color")) {
    if (native2 && g_str_has_prefix(v, "linear-gradient(")) {
      if (!gradients)
        gradients = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
                                          (GDestroyNotify)json_node_free);
      JsonNode *node = g_hash_table_lookup(gradients, v);
      if (!node) {
        GError *e = NULL;
        node = visual_gradient_css(v, &e);
        if (!node)
          die(n, e ? e->message : "Invalid gradient");
        g_hash_table_insert(gradients, g_strdup(v), node);
      }
      s->gradient = node;
      s->fill = "none";
      s->opacity = 1;
    } else if (native2) {
      VisualColor c;
      if (!visual_color_parse(v, &c))
        die(n, "background requires a solid color, transparent, or "
               "linear-gradient()");
      char *color = visual_color_string(c);
      color[7] = 0;
      s->fill = c.a > 0 ? atom(color) : "none";
      s->opacity = c.a;
      s->gradient = NULL;
      g_free(color);
    } else {
      if (!rgb(v) && strcmp(v, "none") && strcmp(v, "transparent"))
        die(n, "background requires #RRGGBB or transparent");
      s->fill = rgb(v) ? atom(v) : "none";
      s->opacity = 1;
      s->gradient = NULL;
    }
  } else if (!strcmp(key, "border-radius")) {
    if (native2 && !strcmp(v, "50%")) {
      s->ellipse = TRUE;
      s->radius = 0;
    } else {
      double r = length(n, v, FALSE);
      if (!native2 && r != 0 && r != 16)
        die(n, "native-1 border-radius supports 0 or 16px");
      s->ellipse = FALSE;
      s->radius = r;
    }
  } else if (!strcmp(key, "border")) {
    if (!strcmp(v, "none") || !strcmp(v, "0"))
      s->border = 0;
    else {
      gchar **parts = g_strsplit(v, " ", -1);
      GPtrArray *tokens = g_ptr_array_new();
      for (guint i = 0; parts[i]; i++)
        if (*parts[i])
          g_ptr_array_add(tokens, parts[i]);
      if (tokens->len != 3 || strcmp(tokens->pdata[1], "solid") ||
          !rgb(tokens->pdata[2]))
        die(n, "border requires WIDTHpx solid #RRGGBB");
      s->border = length(n, tokens->pdata[0], FALSE);
      s->stroke = atom(tokens->pdata[2]);
      g_ptr_array_unref(tokens);
      g_strfreev(parts);
    }
  } else if (!strcmp(key, "flex")) {
    if (strcmp(v, "1"))
      die(n, "flex supports 1");
    s->grow = TRUE;
  } else if (!strcmp(key, "display")) {
    if (strcmp(v, "block") && strcmp(v, "flex") && strcmp(v, "none"))
      die(n, "display supports block, flex, none");
    s->flex = !strcmp(v, "flex");
    s->hidden = !strcmp(v, "none");
  } else if (!strcmp(key, "flex-direction")) {
    if (strcmp(v, "row") && strcmp(v, "column"))
      die(n, "flex-direction supports row or column");
    s->row = !strcmp(v, "row");
  } else if (!strcmp(key, "align-items")) {
    if (strcmp(v, "stretch") && strcmp(v, "flex-start") &&
        strcmp(v, "center") && strcmp(v, "flex-end"))
      die(n, "Unsupported align-items");
    s->items = atom(v);
  } else if (!strcmp(key, "justify-content")) {
    if (strcmp(v, "flex-start") && strcmp(v, "center") &&
        strcmp(v, "flex-end") && strcmp(v, "space-between"))
      die(n, "Unsupported justify-content");
    s->justify = atom(v);
  } else if (!strcmp(key, "box-sizing")) {
    if (strcmp(v, "border-box"))
      die(n, "native-1 uses border-box");
  } else {
    char *message = g_strdup_printf("Unsupported CSS property: %s", key);
    die(n, message);
  }
}
static void declarations(xmlNode *n, Style *s, const char *css) {
  gchar **entries = g_strsplit(css, ";", -1);
  for (guint i = 0; entries[i]; i++) {
    char *e = g_strstrip(entries[i]);
    if (!*e)
      continue;
    char *colon = strchr(e, ':');
    if (!colon)
      die(n, "Expected CSS property: value");
    *colon = 0;
    declaration(n, s, g_strstrip(e), g_strstrip(colon + 1));
  }
  g_strfreev(entries);
}
static gboolean matches(xmlNode *n, const char *selector) {
  if (*selector == '#') {
    xmlChar *id = xmlGetProp(n, BAD_CAST "id");
    gboolean yes = id && !strcmp((char *)id, selector + 1);
    xmlFree(id);
    return yes;
  }
  if (*selector == '.') {
    xmlChar *classes = xmlGetProp(n, BAD_CAST "class");
    gchar **tokens =
        g_strsplit_set(classes ? (char *)classes : "", " \t\r\n", -1);
    gboolean yes = g_strv_contains((const gchar *const *)tokens, selector + 1);
    g_strfreev(tokens);
    xmlFree(classes);
    return yes;
  }
  return !strcmp((char *)n->name, selector);
}
static void scan_svg_nodes(xmlNode *n, guint depth) {
  if (depth > 32)
    die(n, "DOM depth exceeds 32");
  for (; n; n = n->next) {
    if (++nodes > 2048)
      die(n, "DOM exceeds 2048 nodes");
    if (n->type == XML_ELEMENT_NODE) {
      xmlChar *id = xmlGetProp(n, BAD_CAST "id");
      if (id) {
        if (!*id || strlen((char *)id) > 128 || g_hash_table_contains(ids, id))
          die(n, "Duplicate, empty or overlong element id");
        g_hash_table_add(ids, g_strdup((char *)id));
        xmlFree(id);
      }
    }
    if (n->children)
      scan_svg_nodes(n->children, depth + 1);
  }
}
static void scan(xmlNode *n, guint depth) {
  if (depth > 32)
    die(n, "DOM depth exceeds 32");
  for (; n; n = n->next) {
    if (++nodes > 2048)
      die(n, "DOM exceeds 2048 nodes");
    if (n->type == XML_ENTITY_REF_NODE)
      die(n, "Entity references are unsupported");
    if (n->type == XML_ELEMENT_NODE) {
      const char *tag = (char *)n->name;
      if (!strcmp(tag, "svg")) {
        if (!native2)
          die(n, "SVG requires native-2");
        xmlChar *id = xmlGetProp(n, BAD_CAST "id");
        if (id) {
          if (!*id || strlen((char *)id) > 128 ||
              g_hash_table_contains(ids, id))
            die(n, "Duplicate, empty or overlong element id");
          g_hash_table_add(ids, g_strdup((char *)id));
          xmlFree(id);
        }
        if (n->children)
          scan_svg_nodes(n->children, depth + 1);
        continue;
      }

      char *needle = g_strdup_printf("|%s|", tag);
      gboolean known =
          strstr("|html|head|meta|title|style|body|div|main|section|header|nav|"
                 "form|h1|h2|h3|h4|h5|h6|p|label|span|button|input|br|",
                 needle) != NULL;
      g_free(needle);
      if (!known)
        die(n, "Unsupported HTML element");
      xmlChar *id = xmlGetProp(n, BAD_CAST "id");
      if (id) {
        if (!*id || strlen((char *)id) > 128 || g_hash_table_contains(ids, id))
          die(n, "Duplicate, empty or overlong element id");
        g_hash_table_add(ids, g_strdup((char *)id));
        xmlFree(id);
      }
      for (xmlAttr *a = n->properties; a; a = a->next) {
        const char *name = (char *)a->name;
        if (g_str_has_prefix(name, "on") || !strcmp(name, "src") ||
            !strcmp(name, "href"))
          die(n, "Scripts and external assets are unsupported");
        if (strcmp(name, "id") && strcmp(name, "class") &&
            strcmp(name, "style") && strcmp(name, "placeholder") &&
            strcmp(name, "value") && strcmp(name, "type") &&
            strcmp(name, "for") && strcmp(name, "charset") &&
            strcmp(name, "name") && strcmp(name, "content") &&
            strcmp(name, "lang") && strcmp(name, "aria-label"))
          die(n, "Unsupported HTML attribute");
      }
      if (!strcmp(tag, "style")) {
        xmlChar *raw = xmlNodeGetContent(n);
        char *css = keep((char *)raw);
        xmlFree(raw);
        /* Strip CSS comments without changing offsets/line count. */
        for (char *p = css; (p = strstr(p, "/*"));) {
          char *end = strstr(p + 2, "*/");
          if (!end)
            die(n, "Unterminated CSS comment");
          for (char *q = p; q < end + 2; q++)
            if (*q != '\n')
              *q = ' ';
          p = end + 2;
        }
        for (char *p = css; *g_strstrip(p);) {
          char *open = strchr(p, '{'), *end = open ? strchr(open, '}') : NULL;
          if (!open || !end)
            die(n, "Malformed CSS rule");
          *open = 0;
          *end = 0;
          char *sel = g_strstrip(p);
          if (!*sel || strpbrk(sel, " ,>:[]+~@*()#.") !=
                           ((*sel == '#' || *sel == '.') ? sel : NULL))
            die(n, "Use simple tag, .class or #id selectors");
          if (strpbrk(sel + 1, " \t\r\n,>:[]+~@*()#.{}"))
            die(n, "Use simple selectors only");
          Rule *r = g_new0(Rule, 1);
          r->selector = sel;
          r->css = open + 1;
          r->specificity = *sel == '#' ? 100 : *sel == '.' ? 10 : 1;
          r->line = xmlGetLineNo(n);
          if (rules->len >= 256)
            die(n, "Stylesheet exceeds 256 rules");
          Style check = {.font = 16,
                         .line_height = 1.2,
                         .color = "#111827",
                         .family = "Sans",
                         .align = "left",
                         .fill = "none",
                         .opacity = 1,
                         .stroke = "#111827",
                         .items = "stretch",
                         .justify = "flex-start"};
          declarations(n, &check, r->css);
          g_ptr_array_add(rules, r);
          p = end + 1;
        }
      }
    }
    if (n->children)
      scan(n->children, depth + 1);
  }
}
static Style style(xmlNode *n, Style parent) {
  Style s = {.row = TRUE,
             .font = parent.font,
             .line_height = parent.line_height,
             .bold = parent.bold,
             .color = parent.color,
             .family = parent.family,
             .align = parent.align,
             .fill = "none",
             .opacity = 1,
             .stroke = "#111827",
             .items = "stretch",
             .justify = "flex-start"};
  if (!strcmp((char *)n->name, "body"))
    s.fill = "#ffffff";
  if (n->name[0] == 'h' && n->name[1] >= '1' && n->name[1] <= '6' &&
      !n->name[2]) {
    s.font = MAX(14, 32 - (n->name[1] - '1') * 4);
    s.bold = TRUE;
  }
  if (!strcmp((char *)n->name, "button"))
    s.align = "center";
  const int priorities[] = {1, 10, 100};
  for (guint j = 0; j < G_N_ELEMENTS(priorities); j++)
    for (guint i = 0; i < rules->len; i++) {
      Rule *r = rules->pdata[i];
      if (r->specificity == priorities[j] && matches(n, r->selector))
        declarations(n, &s, r->css);
    }
  xmlChar *inline_css = xmlGetProp(n, BAD_CAST "style");
  if (inline_css) {
    declarations(n, &s, (char *)inline_css);
    xmlFree(inline_css);
  }
  if (!s.hidden &&
      (s.font * 72 / dpi < 10 || s.font * 72 / dpi > 200 || s.pad > 100 ||
       s.border > 16 || (s.border > 0 && s.border < .5)))
    die(n, "Computed style exceeds native font/padding/border range");
  return s;
}
static gboolean text_tag(const char *tag) {
  return !strcmp(tag, "p") || !strcmp(tag, "span") || !strcmp(tag, "label") ||
         !strcmp(tag, "button") || !strcmp(tag, "input") ||
         (*tag == 'h' && tag[1] >= '1' && tag[1] <= '6' && !tag[2]);
}
static char *plain(xmlNode *n) {
  GString *s = g_string_new(NULL);
  gboolean space = FALSE;
  for (xmlNode *c = n->children; c; c = c->next) {
    if (c->type == XML_TEXT_NODE) {
      const char *p = (char *)c->content;
      for (; *p; p++) {
        if (g_ascii_isspace(*p)) {
          space = s->len > 0;
          continue;
        }
        if (space && s->len && s->str[s->len - 1] != '\n')
          g_string_append_c(s, ' ');
        space = FALSE;
        g_string_append_c(s, *p);
      }
    } else if (c->type == XML_ELEMENT_NODE && !strcmp((char *)c->name, "br")) {
      g_string_append_c(s, '\n');
      space = FALSE;
    } else if (c->type != XML_COMMENT_NODE)
      die(c, "Rich inline content is unsupported; use separate text blocks");
  }
  return g_string_free(s, FALSE);
}
static void box_free(Box *b) {
  if (!b)
    return;
  g_free(b->key);
  g_free(b->text);
  if (b->vector)
    json_node_free(b->vector);
  g_ptr_array_unref(b->children);
  g_free(b);
}
static double svg_dimension(xmlNode *n, const char *value) {
  char *end;
  double v = g_ascii_strtod(value, &end);
  if (end == value || !isfinite(v) || v <= 0 || v > 10000 ||
      (*end && strcmp(end, "px")))
    die(n, "Invalid SVG dimensions");
  return v;
}
static void svg_styles(xmlNode *node) {
  for (; node; node = node->next) {
    if (node->type == XML_ELEMENT_NODE) {
      for (guint i = 0; i < rules->len; i++)
        if (matches(node, ((Rule *)rules->pdata[i])->selector))
          die(node, "SVG child stylesheets are unsupported; use presentation "
                    "attributes");
      if (node->children)
        svg_styles(node->children);
    }
  }
}
static Box *build(xmlNode *n, Style parent, const char *path) {
  Box *b = g_new0(Box, 1);
  b->node = n;
  b->style = style(n, parent);
  b->children = g_ptr_array_new_with_free_func((GDestroyNotify)box_free);
  xmlChar *id = xmlGetProp(n, BAD_CAST "id");
  b->key = id ? g_strconcat("#", (char *)id, NULL) : g_strdup(path);
  xmlFree(id);
  if (!strcmp((char *)n->name, "svg")) {
    svg_styles(n->children);
    if (strcmp(b->style.fill, "none") || b->style.gradient || b->style.border ||
        b->style.pad || b->style.radius || b->style.ellipse)
      die(n, "SVG CSS supports dimensions, margin, layout and current color; "
             "put decorations on a container");
    VisualColor c;
    visual_color_parse(b->style.color, &c);
    GError *e = NULL;
    b->vector = svg_native(n, c, &e);
    if (!b->vector)
      die(n, e ? e->message : "Invalid SVG icon");
    JsonArray *view = json_object_get_array_member(
        json_node_get_object(b->vector), "view_box");
    xmlChar *width = xmlGetProp(n, BAD_CAST "width"),
            *height = xmlGetProp(n, BAD_CAST "height");
    if (!b->style.w)
      b->style.w = width ? svg_dimension(n, (char *)width)
                         : json_array_get_double_element(view, 2);
    if (!b->style.h && height)
      b->style.h = svg_dimension(n, (char *)height);
    xmlFree(width);
    xmlFree(height);
    return b;
  }
  if (b->style.hidden)
    return b;
  if (text_tag((char *)n->name)) {
    if (!strcmp((char *)n->name, "input")) {
      xmlChar *v = xmlGetProp(n, BAD_CAST "value");
      if (!v)
        v = xmlGetProp(n, BAD_CAST "placeholder");
      b->text = g_strdup(v ? (char *)v : "");
      xmlFree(v);
    } else
      b->text = plain(n);
  } else {
    guint index = 0;
    gboolean has_text = FALSE, has_elements = FALSE;
    for (xmlNode *c = n->children; c; c = c->next) {
      if (c->type == XML_TEXT_NODE) {
        const char *t = (char *)c->content;
        while (*t && g_ascii_isspace(*t))
          t++;
        has_text |= *t != 0;
      }
      if (c->type != XML_ELEMENT_NODE)
        continue;
      has_elements = TRUE;
      char *child = g_strdup_printf("%s/%u", path, index++);
      g_ptr_array_add(b->children, build(c, b->style, child));
      g_free(child);
    }
    if (has_text && has_elements)
      die(n, "Use a text block for mixed text/container content");
    if (has_text)
      b->text = plain(n);
  }
  if (b->text && strlen(b->text) > 16384)
    die(n, "Text exceeds native label limit");
  return b;
}
static double text_height(Box *b, double w) {
  Style *s = &b->style;
  PangoFontDescription *f =
      native_text_setup(measure, b->text, s->family, s->font * 72 / dpi,
                        s->bold, s->align, s->line_height, w);
  PangoRectangle ink, logical;
  pango_layout_get_pixel_extents(measure, &ink, &logical);
  pango_font_description_free(f);
  double width =
      MAX(ink.x + ink.width, logical.x + logical.width) - MIN(ink.x, logical.x);
  if (width > w + .5)
    die(b->node,
        "Text does not fit its width; increase width or split the text");
  return MAX(ink.y + ink.height, logical.y + logical.height) -
         MIN(ink.y, logical.y);
}
static void shift(Box *b, double dx, double dy) {
  b->x += dx;
  b->y += dy;
  for (guint i = 0; i < b->children->len; i++)
    shift(b->children->pdata[i], dx, dy);
}
static void layout(Box *b, double available, double forced) {
  Style *s = &b->style;
  if (s->hidden)
    return;
  b->w = forced >= 0 ? forced
         : s->w      ? (s->percent ? available * s->w / 100 : s->w)
                     : available - 2 * s->margin;
  double inset = s->pad + s->border, inner = b->w - 2 * inset;
  if (inner < 1 || !isfinite(inner))
    die(b->node, "Content width must be positive");
  if (b->vector) {
    JsonArray *view = json_object_get_array_member(
        json_node_get_object(b->vector), "view_box");
    b->h = s->h ? s->h
                : b->w * json_array_get_double_element(view, 3) /
                      json_array_get_double_element(view, 2);
    if (!isfinite(b->h) || b->h < 1 || b->h > 1000000)
      die(b->node, "Invalid SVG layout size");
    return;
  }
  if (b->text) {
    double h = *b->text ? text_height(b, inner) : s->font * 1.2;
    b->h = s->h ? s->h : MAX(1, ceil(h + 2 * inset));
    if (h > b->h - 2 * inset + .5)
      die(b->node, "Text exceeds fixed height; use auto height or increase it");
    return;
  }
  guint count = 0, grow = 0;
  double fixed = 0, content = 0, maxh = 0;
  gboolean row = s->flex && s->row;
  for (guint i = 0; i < b->children->len; i++) {
    Box *c = b->children->pdata[i];
    if (c->style.hidden)
      continue;
    count++;
    if (c->style.grow && !row)
      die(c->node, "native-1 flex:1 requires a flex row");
    if (row) {
      if (c->style.grow && !c->style.w)
        grow++;
      else {
        if (!c->style.w)
          die(c->node, "Row children need width or flex:1");
        fixed += (c->style.percent ? inner * c->style.w / 100 : c->style.w);
      }
      fixed += 2 * c->style.margin;
    }
  }
  double gaps = count > 0 ? s->gap * (count - 1) : 0,
         remaining = inner - fixed - gaps;
  if (row && remaining < -.01)
    die(b->node, "Flex row is wider than its container");
  double lead = 0, spacing = s->gap;
  if (row && !grow) {
    if (!strcmp(s->justify, "center"))
      lead = remaining / 2;
    else if (!strcmp(s->justify, "flex-end"))
      lead = remaining;
    else if (!strcmp(s->justify, "space-between") && count > 1)
      spacing += remaining / (count - 1);
  }
  content = lead;
  gboolean first = TRUE;
  for (guint i = 0; i < b->children->len; i++) {
    Box *c = b->children->pdata[i];
    if (c->style.hidden)
      continue;
    if (!first)
      content += row ? spacing : s->gap;
    first = FALSE;
    double forced_w =
        row ? (c->style.grow && !c->style.w
                   ? remaining / MAX(1, grow)
                   : (c->style.percent ? inner * c->style.w / 100 : c->style.w))
            : -1;
    layout(c, inner, forced_w);
    if (c->w + 2 * c->style.margin > inner + .01)
      die(c->node, "Content width exceeds container");
    shift(c, inset + c->style.margin + (row ? content : 0),
          inset + c->style.margin + (row ? 0 : content));
    if (row) {
      content += c->w + 2 * c->style.margin;
      maxh = MAX(maxh, c->h + 2 * c->style.margin);
    } else
      content += c->h + 2 * c->style.margin;
  }
  double natural = row ? maxh : content;
  b->h = s->h ? s->h : MAX(1, natural + 2 * inset);
  if (s->h && natural > b->h - 2 * inset + .5)
    die(b->node, "Content exceeds fixed container height");
  double vertical_extra = MAX(0, b->h - 2 * inset - natural);
  guint visible = 0;
  for (guint i = 0; i < b->children->len; i++) {
    Box *c = b->children->pdata[i];
    if (c->style.hidden)
      continue;
    if (s->flex && !row) {
      double move = !strcmp(s->justify, "center")     ? vertical_extra / 2
                    : !strcmp(s->justify, "flex-end") ? vertical_extra
                    : !strcmp(s->justify, "space-between") && count > 1
                        ? visible * vertical_extra / (count - 1)
                        : 0;
      shift(c, 0, move);
      visible++;
    }
    if (row && !strcmp(s->items, "stretch") && !c->style.h)
      c->h = MAX(c->h, b->h - 2 * inset - 2 * c->style.margin);
    double extra = row ? b->h - 2 * inset - c->h - 2 * c->style.margin
                       : inner - c->w - 2 * c->style.margin;
    if (!strcmp(s->items, "center"))
      shift(c, row ? 0 : extra / 2, row ? extra / 2 : 0);
    else if (!strcmp(s->items, "flex-end"))
      shift(c, row ? 0 : extra, row ? extra : 0);
  }
}
static void number(JsonObject *o, const char *key, double value) {
  json_object_set_double_member(o, key, value);
}
static void string(JsonObject *o, const char *key, const char *value) {
  json_object_set_string_member(o, key, value);
}
static void emit(Box *b) {
  Style *s = &b->style;
  if (s->hidden)
    return;
  gboolean background = strcmp(s->fill, "none") || s->border || s->gradient;
  if (background || b->text || b->vector) {
    if (json_array_get_length(objects) >= 1000)
      die(b->node, "Generated page exceeds 1000 objects");
    if (fabs(b->x) > 1000000 || fabs(b->y) > 1000000 ||
        fabs(b->x + b->w) > 1000000 || fabs(b->y + b->h) > 1000000)
      die(b->node, "Geometry exceeds canvas limits");
    JsonObject *o = json_object_new();
    char *hash = g_compute_checksum_for_string(G_CHECKSUM_SHA256, b->key, -1);
    char *id = g_strdup_printf("h/%s/%.24s", page_hash, hash);
    string(o, "id", id);
    g_free(id);
    g_free(hash);
    string(o, "type",
           b->vector    ? "vector"
           : background ? (s->ellipse  ? "ellipse"
                           : s->radius ? "rounded"
                                       : "rectangle")
                        : "text");
    string(o, "_html_element", b->key);
    string(o, "label", b->text ? b->text : "");
    number(o, "x", b->x);
    number(o, "y", b->y);
    number(o, "w", b->w);
    number(o, "h", b->h);
    string(o, "fill", s->fill);
    number(o, "fill_opacity", b->vector ? 1 : s->opacity);
    if (native2 && background && !s->border)
      number(o, "stroke_opacity", 0);
    if (native2 && background && s->radius && s->radius != 16)
      number(o, "corner_radius", s->radius);
    if (s->gradient)
      json_object_set_member(o, "fill_gradient", json_node_copy(s->gradient));
    if (b->vector)
      json_object_set_member(o, "vector", json_node_copy(b->vector));
    string(o, "stroke",
           s->border                               ? s->stroke
           : background && strcmp(s->fill, "none") ? s->fill
                                                   : s->color);
    number(o, "width", MAX(.5, s->border));
    string(o, "font", s->family);
    number(o, "font_size", s->font * 72 / dpi);
    json_object_set_boolean_member(o, "bold", s->bold);
    string(o, "text_color", s->color);
    string(o, "align", s->align);
    string(o, "valign",
           b->text && background &&
                   (!strcmp((char *)b->node->name, "button") ||
                    !strcmp((char *)b->node->name, "input"))
               ? "center"
               : "top");
    number(o, "padding", s->pad + s->border);
    number(o, "line_height", s->line_height);
    string(o, "fit", "wrap");
    json_array_add_object_element(objects, o);
  }
  for (guint i = 0; i < b->children->len; i++)
    emit(b->children->pdata[i]);
}
int main(void) {
  strings = g_ptr_array_new_with_free_func(g_free);
  values = g_string_chunk_new(1024);
  rules = g_ptr_array_new_with_free_func(g_free);
  ids = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  GString *input = g_string_new(NULL);
  char buffer[4096];
  gsize size;
  while ((size = fread(buffer, 1, sizeof buffer, stdin))) {
    if (input->len + size > OUTPUT_MAX)
      die(NULL, "Compiler input exceeds 256 KiB");
    g_string_append_len(input, buffer, size);
  }
  JsonParser *parser = json_parser_new();
  GError *error = NULL;
  if (!json_parser_load_from_data(parser, input->str, input->len, &error))
    die(NULL, "Invalid compiler request");
  JsonNode *root = json_parser_get_root(parser);
  if (!JSON_NODE_HOLDS_OBJECT(root))
    die(NULL, "Expected compiler object");
  JsonObject *job = json_node_get_object(root);
  if (!json_object_has_member(job, "source") ||
      !json_object_has_member(job, "page_id") ||
      !json_object_has_member(job, "width"))
    die(NULL, "Missing source, page_id or width");
  /* Older running editors omit this field; modern editors always pass it. */
  const char *profile = json_object_has_member(job, "profile")
                            ? json_object_get_string_member(job, "profile")
                            : "native-1";
  if (!profile || (strcmp(profile, "native-1") && strcmp(profile, "native-2")))
    die(NULL, "Unknown HTML profile");
  native2 = !strcmp(profile, "native-2");
  const char *source = json_object_get_string_member(job, "source"),
             *page = json_object_get_string_member(job, "page_id");
  if (!source || !page || !g_utf8_validate(source, -1, NULL) ||
      strlen(source) > SOURCE_MAX || !*page || strlen(page) > 128)
    die(NULL, "Invalid source or page id");
  dpi = json_object_has_member(job, "dpi")
            ? json_object_get_double_member(job, "dpi")
            : 96;
  double width = json_object_get_double_member(job, "width"),
         x = json_object_has_member(job, "x")
                 ? json_object_get_double_member(job, "x")
                 : 0,
         y = json_object_has_member(job, "y")
                 ? json_object_get_double_member(job, "y")
                 : 0;
  if (!isfinite(dpi) || dpi < 36 || dpi > 600 || !isfinite(width) ||
      width <= 0 || width > 10000 || !isfinite(x) || !isfinite(y))
    die(NULL, "Invalid dimensions or font DPI");
  char *hash = g_compute_checksum_for_string(G_CHECKSUM_SHA256, page, -1);
  memcpy(page_hash, hash, 16);
  g_free(hash);
  htmlDocPtr doc = htmlReadMemory(
      source, strlen(source), NULL, "UTF-8",
      HTML_PARSE_NONET | HTML_PARSE_NODEFDTD | HTML_PARSE_NOERROR |
          HTML_PARSE_NOWARNING | HTML_PARSE_COMPACT);
  if (!doc)
    die(NULL, "HTML parse failed");
  if (doc->intSubset && (doc->intSubset->ExternalID ||
                         doc->intSubset->SystemID || doc->intSubset->entities))
    die(NULL, "External doctypes and entity definitions are unsupported");
  xmlNode *html = xmlDocGetRootElement(doc), *body = NULL;
  scan(html, 0);
  for (xmlNode *n = html->children; n; n = n->next)
    if (n->type == XML_ELEMENT_NODE && !strcmp((char *)n->name, "body"))
      body = n;
  if (!body)
    die(NULL, "body is required");
  cairo_surface_t *surface =
      cairo_recording_surface_create(CAIRO_CONTENT_ALPHA, NULL);
  cairo_t *cr = cairo_create(surface);
  measure = pango_cairo_create_layout(cr);
  pango_cairo_context_set_resolution(pango_layout_get_context(measure), dpi);
  Box *box = build(body,
                   (Style){.font = 16,
                           .line_height = 1.2,
                           .color = "#111827",
                           .family = "Sans",
                           .align = "left"},
                   "body");
  if (box->style.w &&
      fabs((box->style.percent ? width * box->style.w / 100 : box->style.w) -
           width) > .01)
    die(body, "body width conflicts with requested page width");
  layout(box, width, width);
  shift(box, x + box->style.margin, y + box->style.margin);
  objects = json_array_new();
  emit(box);
  JsonObject *out = json_object_new();
  json_object_set_array_member(out, "objects", objects);
  number(out, "width", box->w);
  number(out, "height", box->h);
  string(out, "profile", native2 ? "native-2" : "native-1");
  JsonNode *result = json_node_new(JSON_NODE_OBJECT);
  json_node_take_object(result, out);
  struct rusage usage;
  getrusage(RUSAGE_SELF, &usage);
  guint64 peak = (guint64)usage.ru_maxrss * 1024;
  gchar *rollup = NULL;
  if (g_file_get_contents("/proc/self/smaps_rollup", &rollup, NULL, NULL)) {
    char *rss = strstr(rollup, "Rss:");
    if (rss)
      peak = MAX(peak, g_ascii_strtoull(rss + 4, NULL, 10) * 1024);
    g_free(rollup);
  }
  JsonObject *resources = json_object_new();
  json_object_set_int_member(resources, "peak_rss_bytes", peak);
  json_object_set_double_member(
      resources, "cpu_seconds",
      usage.ru_utime.tv_sec + usage.ru_utime.tv_usec / 1e6 +
          usage.ru_stime.tv_sec + usage.ru_stime.tv_usec / 1e6);
  json_object_set_object_member(out, "compiler", resources);
  JsonGenerator *g = json_generator_new();
  json_generator_set_root(g, result);
  gsize bytes;
  char *encoded = json_generator_to_data(g, &bytes);
  if (bytes > OUTPUT_MAX)
    die(body, "Expanded page exceeds 256 KiB; split it into smaller pages");
  fwrite(encoded, 1, bytes, stdout);
  fputc('\n', stdout);
  g_free(encoded);
  g_object_unref(g);
  json_node_free(result);
  box_free(box);
  g_object_unref(measure);
  cairo_destroy(cr);
  cairo_surface_destroy(surface);
  xmlFreeDoc(doc);
  g_object_unref(parser);
  g_string_free(input, TRUE);
  g_ptr_array_unref(strings);
  g_string_chunk_free(values);
  g_clear_pointer(&families, g_hash_table_unref);
  g_ptr_array_unref(rules);
  g_hash_table_unref(ids);
  g_clear_pointer(&gradients, g_hash_table_unref);
  xmlCleanupParser();
  pango_cairo_font_map_set_default(NULL);
  cairo_debug_reset_static_data();
  return 0;
}
