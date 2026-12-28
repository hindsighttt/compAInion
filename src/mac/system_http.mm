#include "system_http.hpp"

#import <Foundation/Foundation.h>

#include <condition_variable>
#include <mutex>

namespace {
constexpr std::size_t mostWaiting = 4u << 20; // More than this isn't taken in before someone reads it.

NSString* text(const std::string& words) { return [NSString stringWithUTF8String:words.c_str()] ?: @""; }

struct Shared {
    std::mutex lock;
    std::condition_variable wake;
    NSHTTPURLResponse* response = nil;
    std::string data, error;
    bool redirects = true, finished = false, cut = false, cancelled = false;
};
} // namespace

@interface CompainionHttpAnswer : NSObject <NSURLSessionDataDelegate> {
@public
    std::shared_ptr<Shared> shared;
}
@end

@implementation CompainionHttpAnswer
- (void)URLSession:(NSURLSession*)session task:(NSURLSessionTask*)task willPerformHTTPRedirection:(NSHTTPURLResponse*)response
        newRequest:(NSURLRequest*)request completionHandler:(void (^)(NSURLRequest*))done {
    done(shared->redirects ? request : nil);
}
// No name and password are ever offered. The server's certificate is checked as usual.
- (void)URLSession:(NSURLSession*)session task:(NSURLSessionTask*)task didReceiveChallenge:(NSURLAuthenticationChallenge*)challenge
 completionHandler:(void (^)(NSURLSessionAuthChallengeDisposition, NSURLCredential*))done {
    const bool certificate = [challenge.protectionSpace.authenticationMethod isEqualToString:NSURLAuthenticationMethodServerTrust];
    done(certificate ? NSURLSessionAuthChallengePerformDefaultHandling : NSURLSessionAuthChallengeRejectProtectionSpace, nil);
}
- (void)URLSession:(NSURLSession*)session dataTask:(NSURLSessionDataTask*)task didReceiveResponse:(NSURLResponse*)response
 completionHandler:(void (^)(NSURLSessionResponseDisposition))done {
    {
        const std::lock_guard hold(shared->lock);
        if ([response isKindOfClass:NSHTTPURLResponse.class]) shared->response = static_cast<NSHTTPURLResponse*>(response);
    }
    shared->wake.notify_all();
    done(NSURLSessionResponseAllow);
}
- (void)URLSession:(NSURLSession*)session dataTask:(NSURLSessionDataTask*)task didReceiveData:(NSData*)data {
    std::unique_lock hold(shared->lock);
    [data enumerateByteRangesUsingBlock:^(const void* bytes, NSRange range, BOOL*) {
        self->shared->data.append(static_cast<const char*>(bytes), range.length);
    }];
    shared->wake.notify_all();
    shared->wake.wait(hold, [&] { return shared->cancelled || shared->data.size() < mostWaiting; });
}
- (void)URLSession:(NSURLSession*)session task:(NSURLSessionTask*)task didCompleteWithError:(NSError*)error {
    {
        const std::lock_guard hold(shared->lock);
        shared->finished = true;
        shared->cut = error != nil;
        if (error) shared->error = error.localizedDescription.UTF8String ?: "";
    }
    shared->wake.notify_all();
}
@end

namespace waifu::mac {

struct HttpStream::Impl {
    std::shared_ptr<Shared> shared = std::make_shared<Shared>();
    NSURLSession* session = nil;
    NSURLSessionDataTask* task = nil;
};

HttpStream::HttpStream(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
HttpStream::~HttpStream() { cancel(); }

std::shared_ptr<HttpStream> HttpStream::open(const HttpRequest& request) {
    auto impl = std::make_unique<Impl>();
    @autoreleasepool {
        NSURL* url = [NSURL URLWithString:text(request.url)];
        if (!url) {
            impl->shared->finished = impl->shared->cut = true;
            impl->shared->error = "That isn't an address";
            return std::shared_ptr<HttpStream>(new HttpStream(std::move(impl)));
        }
        impl->shared->redirects = request.followRedirects;
        // Nothing is kept: no cookies, no cache, no passwords.
        NSURLSessionConfiguration* configuration = NSURLSessionConfiguration.ephemeralSessionConfiguration;
        configuration.HTTPShouldSetCookies = NO;
        configuration.HTTPCookieAcceptPolicy = NSHTTPCookieAcceptPolicyNever;
        configuration.requestCachePolicy = NSURLRequestReloadIgnoringLocalCacheData;
        configuration.URLCredentialStorage = nil;
        configuration.timeoutIntervalForRequest = request.timeoutSeconds; // Without any news.
        NSMutableURLRequest* asked = [NSMutableURLRequest requestWithURL:url];
        asked.HTTPMethod = text(request.method);
        [asked setValue:@"compAInion" forHTTPHeaderField:@"User-Agent"];
        [asked setValue:@"identity" forHTTPHeaderField:@"Accept-Encoding"]; // So lengths are those of the file itself.
        for (const auto& line : request.headers) {
            const auto colon = line.find(':');
            if (colon == std::string::npos) continue;
            const auto value = line.find_first_not_of(' ', colon + 1);
            [asked setValue:text(value == std::string::npos ? std::string() : line.substr(value)) forHTTPHeaderField:text(line.substr(0, colon))];
        }
        if (!request.body.empty()) asked.HTTPBody = [NSData dataWithBytes:request.body.data() length:request.body.size()];
        CompainionHttpAnswer* answer = [CompainionHttpAnswer new];
        answer->shared = impl->shared;
        impl->session = [NSURLSession sessionWithConfiguration:configuration delegate:answer delegateQueue:nil];
        impl->task = [impl->session dataTaskWithRequest:asked];
        [impl->task resume];
        [impl->session finishTasksAndInvalidate]; // Lets go of the delegate once this one is over.
    }
    return std::shared_ptr<HttpStream>(new HttpStream(std::move(impl)));
}

int HttpStream::status() {
    auto& s = *impl_->shared;
    std::unique_lock hold(s.lock);
    s.wake.wait(hold, [&] { return s.response || s.finished || s.cancelled; });
    return s.response && !s.cancelled ? static_cast<int>(s.response.statusCode) : 0;
}
std::string HttpStream::header(std::string_view name) const {
    @autoreleasepool {
        const std::lock_guard hold(impl_->shared->lock);
        NSString* value = [impl_->shared->response valueForHTTPHeaderField:text(std::string(name))];
        return value ? std::string(value.UTF8String ?: "") : std::string();
    }
}
bool HttpStream::read(std::string& piece) {
    auto& s = *impl_->shared;
    piece.clear();
    {
        std::unique_lock hold(s.lock);
        s.wake.wait(hold, [&] { return s.cancelled || s.finished || !s.data.empty(); });
        if (s.cancelled) return false;
        if (s.data.empty()) return !s.cut;
        piece.swap(s.data);
    }
    s.wake.notify_all();
    return true;
}
void HttpStream::cancel() {
    {
        const std::lock_guard hold(impl_->shared->lock);
        if (std::exchange(impl_->shared->cancelled, true)) return;
    }
    impl_->shared->wake.notify_all();
    [impl_->task cancel];
}
std::string HttpStream::error() const {
    const std::lock_guard hold(impl_->shared->lock);
    return impl_->shared->error;
}

HttpResponse fetch(const HttpRequest& request) {
    const auto stream = HttpStream::open(request);
    HttpResponse response;
    response.status = stream->status();
    for (std::string piece; response.status;) {
        if (!stream->read(piece)) {
            response.status = 0;
            break;
        }
        if (piece.empty()) break;
        response.body += piece;
    }
    if (!response.status) response.error = stream->error();
    return response;
}

} // namespace waifu::mac
