#include "jamzero/desktop/app_update.hpp"

#import <Foundation/Foundation.h>

#include <dispatch/dispatch.h>

namespace jamzero::desktop {

bool HttpsSource::fetch(const std::string& url, const std::function<bool(const uint8_t*, size_t)>& sink, std::string* error) {
    @autoreleasepool {
        NSURL* address = [NSURL URLWithString:[NSString stringWithUTF8String:url.c_str()]];
        if (!address || ![[address scheme] isEqualToString:@"https"]) {
            if (error) *error = "not a web address";
            return false;
        }
        NSMutableURLRequest* request = [NSMutableURLRequest requestWithURL:address cachePolicy:NSURLRequestReloadIgnoringLocalCacheData
                                                           timeoutInterval:15];
        [request setValue:@"application/vnd.github+json" forHTTPHeaderField:@"Accept"];
        [request setValue:@"JamZero" forHTTPHeaderField:@"User-Agent"];  // GitHub's API refuses requests without one
        NSURLSessionConfiguration* config = [NSURLSessionConfiguration ephemeralSessionConfiguration];
        config.timeoutIntervalForResource = 15;
        NSURLSession* session = [NSURLSession sessionWithConfiguration:config];
        __block NSData* body = nil;
        __block NSInteger status = 0;
        __block NSString* failure = nil;
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        NSURLSessionDataTask* task = [session dataTaskWithRequest:request
                                                completionHandler:^(NSData* data, NSURLResponse* response, NSError* err) {
                                                  if (err) failure = [err localizedDescription];
                                                  else {
                                                      body = data;
                                                      if ([response isKindOfClass:[NSHTTPURLResponse class]]) status = [(NSHTTPURLResponse*)response statusCode];
                                                  }
                                                  dispatch_semaphore_signal(done);
                                                }];
        [task resume];
        dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);  // the session's own timeout ends it
        [session finishTasksAndInvalidate];
        if (failure) {
            if (error) *error = [failure UTF8String];
            return false;
        }
        if (status != 200) {
            if (error) *error = status == 404 ? std::string(update::kNotFound) : "the server answered " + std::to_string(status);
            return false;
        }
        if ([body length] > 0 && !sink(static_cast<const uint8_t*>([body bytes]), [body length])) {
            if (error) error->clear();  // the sink refused it: its own reason
            return false;
        }
        return true;
    }
}

}  // namespace jamzero::desktop
