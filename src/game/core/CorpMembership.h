#pragma once

#include "sim/Protocol.h"

#include <optional>
#include <string>
#include <vector>

namespace CorpUi
{

struct Review
{
    std::string title;
    std::string detail;
    std::string refusal;  // A known reason to disable the action. The server decides.
};

Review ReviewAction(const Proto::CorpView& view, const std::string& me, const Proto::CorpAct& act);
std::string InvitationKey(const Proto::CorpInvite& invite);

// The pilot names here are canonical account names, as in CorpView. Keep the decision
// the pilot saw until they confirm or cancel it, even if the roster is re-sorted.
class Membership
{
public:
    // Call on every received view, including when the window is hidden.
    void               Sync(const Proto::CorpView& view, const std::string& me);
    void               Select(const std::string& pilot);
    const std::string& Selected() const { return selected_; }

    bool Begin(const Proto::CorpView& view, const std::string& me, const Proto::CorpAct& act);
    bool IsPending() const { return !act_.verb.empty(); }
    const Review& Current() const { return review_; }
    void          Cancel();
    // Only the original action can come back, once, and only while it still applies.
    std::optional<Proto::CorpAct> Confirm(const Proto::CorpView& view, const std::string& me);

private:
    std::string              me_, corp_, selected_;
    Proto::CorpAct           act_;
    Review                   review_;
    std::vector<std::string> scope_;
};

}  // namespace CorpUi
