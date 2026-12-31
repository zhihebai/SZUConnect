#pragma once

#include <utility>
#include "szu/win/http.hpp"

namespace szu::win {

// Release redirect URLs may be signed. Keep them out of general HTTP responses and logs.
struct ReleaseResponse : HttpResponse {
    ReleaseResponse() = default;
    ReleaseResponse(HttpResponse response) : HttpResponse(std::move(response)) {}
    std::string location, retry_after, remaining, reset, length;
};

ReleaseResponse release_get(const HttpRequest& request, const CancelToken& token);

}  // namespace szu::win
