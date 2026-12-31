#include "ui/Focus.h"
#include "ui/Fonts.h"

#include "raylib.h"

#include <algorithm>

namespace Ui
{

void Focus::Take(std::string_view owner, std::string_view field)
{
    if (Holds(owner, field))
        return;
    if (Taken())
        Release(Blur::Elsewhere);
    // Taking back a focus lost earlier this frame -- the press that released it landed on
    // the field itself -- is not a loss.
    lost_.erase(std::remove_if(lost_.begin(), lost_.end(),
                               [&](const Lost& l) { return l.owner == owner && l.field == field; }),
                lost_.end());
    owner_.assign(owner);
    field_.assign(field);
    seen_ = true;
}

bool Focus::Holds(std::string_view owner, std::string_view field) const
{
    return Taken() && owner_ == owner && field_ == field;
}

void Focus::Release(Blur why)
{
    if (!Taken())
        return;
    lost_.push_back({ owner_, field_, why });
    owner_.clear();
    field_.clear();
}

void Focus::ReleaseOwner(std::string_view owner, Blur why)
{
    if (Taken() && owner_ == owner)
        Release(why);
}

void Focus::Seen(std::string_view owner, std::string_view field)
{
    if (Holds(owner, field))
        seen_ = true;
}

void Focus::EndFrame()
{
    visible_.swap(drawing_);
    drawing_.clear();
    // A field hears why it lost the focus in the frame it lost it; one that has not asked
    // by now is not being drawn.
    lost_.clear();
    if (Taken() && !seen_)
        Release(Blur::Elsewhere);
    seen_ = false;
}

void Focus::FieldBox(std::string_view owner, std::string_view field, float x, float y, float w,
                     float h)
{
    if (w > 0 && h > 0)
        drawing_.push_back({ std::string(owner), std::string(field), x, y, x + w, y + h });
}

void Focus::PressField(std::string_view owner, float x, float y)
{
    for (auto it = visible_.rbegin(); it != visible_.rend(); ++it)
        if (it->owner == owner && x >= it->left && x < it->right && y >= it->top && y < it->bottom)
        {
            Take(owner, it->id);
            seen_ = false;  // the field must still be drawn this frame to keep the keyboard
            return;
        }
}

Focus::Blur Focus::TakeBlur(std::string_view owner, std::string_view field)
{
    for (auto it = lost_.begin(); it != lost_.end(); ++it)
        if (it->owner == owner && it->field == field)
        {
            const Blur why = it->why;
            lost_.erase(it);
            return why;
        }
    return Blur::None;
}

EditResult EditText(std::string& text, const KeyInput& in, size_t maxLength, bool (*accept)(char),
                    bool cyrillic)
{
    EditResult r;
    for (int i = 0; i < in.backspace && !text.empty(); i++)
    {
        size_t start = text.size() - 1;
        while (start > 0 && ((unsigned char)text[start] & 0xC0) == 0x80)
            --start;
        text.erase(start);
        r.changed = true;
    }
    size_t length =
        cyrillic && !in.chars.empty() ? (size_t)GetCodepointCount(text.c_str()) : text.size();
    size_t i = 0;
    for (; i < in.chars.size() && length < maxLength;)
    {
        const unsigned char c = (unsigned char)in.chars[i];
        int                 bytes = 1;
        if (c >= 32 && c <= 126 && (!accept || accept((char)c)))
            text += (char)c;
        else if (cyrillic && !accept &&
                 CyrillicLetter(GetCodepointNext(in.chars.c_str() + i, &bytes)) && bytes == 2)
            text.append(in.chars, i, 2);
        else
        {
            r.rejected = true;
            ++i;
            continue;
        }
        i += (size_t)bytes;
        ++length;
        r.changed = true;
    }
    r.rejected = r.rejected || in.unsupported || i != in.chars.size();
    r.submitted = in.enter;
    return r;
}

KeyInput ReadKeys()
{
    KeyInput k;
    for (int c = GetCharPressed(); c != 0; c = GetCharPressed())
        if (c >= 32 && c < 127)
            k.chars += (char)c;
        else if (CyrillicLetter(c))
        {
            int         bytes = 0;
            const char* utf8 = CodepointToUTF8(c, &bytes);
            k.chars.append(utf8, (size_t)bytes);
        }
        else if (c >= 32)
            k.unsupported = true;
    // Held, it repeats, as every text box does.
    if (IsKeyPressed(KEY_BACKSPACE) || IsKeyPressedRepeat(KEY_BACKSPACE))
        k.backspace = 1;
    k.enter = IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER);
    return k;
}

}  // namespace Ui
