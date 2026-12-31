#pragma once

#include "ui/Fonts.h"

#include <string>
#include <vector>

// The same list over an arrival view at launch and over the live world on Escape.
namespace Entry
{
enum class Symbol
{
    Next,
    Servers,
    Local,
    Settings,
    Disconnect,
    Quit,
    Back,
    Edit,
    Check,
    Uncheck,
    More,
    Less
};
struct Row
{
    std::string label;
    Symbol      icon;
};

// The first row is the main action. Returns an activated index or -1.
int Menu(int& selected, const std::vector<Row>& rows, const std::string& subtitle,
         const std::string& tip, const std::string& footer);

struct Page
{
    float w, h, unit, left, width;
    Page();
    void Header(const std::string& footer, bool list) const;
    void Paragraph(float centre, const std::string& text, Color color) const;
    void Text(float x, float centre, float em, const std::string& text, Color color,
              Ui::Face face = Ui::Face::Regular, float maxWidth = 0) const;
    void Icon(Symbol symbol, float x, float centre, float size, Color color) const;
};
}  // namespace Entry
