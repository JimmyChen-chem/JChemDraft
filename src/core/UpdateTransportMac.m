// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>
#include <stddef.h>
#include <stdint.h>

typedef void (*XdcMacHttpCallback)(int ok,
                                   int httpStatus,
                                   int timedOut,
                                   int cancelled,
                                   const char* body,
                                   size_t bodyLen,
                                   const char* errorMsg,
                                   void* userData);

static const NSUInteger kXdcMaxResponseBytes = 2U * 1024U * 1024U;
static const NSInteger kXdcMaxRedirects = 5;

@interface XdcMacHttpTask : NSObject <NSURLSessionDataDelegate>
@property (nonatomic, assign) XdcMacHttpCallback callback;
@property (nonatomic, assign) void* userData;
@property (nonatomic, assign) BOOL allowHttpLoopback;
@property (nonatomic, assign) BOOL delivered;
@property (nonatomic, assign) NSInteger httpStatus;
@property (nonatomic, assign) NSInteger redirectCount;
@property (nonatomic, strong) NSMutableData* buffer;
@property (nonatomic, strong) NSOperationQueue* serialQueue;
@property (nonatomic, strong) NSURLSession* session;
@property (nonatomic, strong) NSURLSessionDataTask* dataTask;
- (void)cancelRequest;
@end

@implementation XdcMacHttpTask

// Always executed on self.serialQueue (maxConcurrentOperationCount == 1).
- (void)deliverOnQueueOk:(BOOL)ok timedOut:(BOOL)timedOut cancelled:(BOOL)cancelled error:(NSString*)err {
    if (self.delivered) return;
    self.delivered = YES;

    XdcMacHttpCallback cb = self.callback;
    void* ud = self.userData;
    self.callback = NULL;
    self.userData = NULL;

    if (cb) {
        const char* bodyPtr = (!cancelled && self.buffer) ? (const char*)[self.buffer bytes] : "";
        size_t bodyLen = (!cancelled && self.buffer) ? (size_t)[self.buffer length] : 0;
        const char* errUtf8 = err ? [err UTF8String] : "";
        cb(ok ? 1 : 0, (int)self.httpStatus, timedOut ? 1 : 0, cancelled ? 1 : 0, bodyPtr, bodyLen, errUtf8, ud);
    }

    if (cancelled) {
        [self.dataTask cancel];
        [self.session invalidateAndCancel];
    } else {
        [self.session finishTasksAndInvalidate];
    }
    self.session = nil;
    self.dataTask = nil;
}

- (void)cancelRequest {
    NSOperationQueue* q = self.serialQueue;
    if (!q) return;
    [q addOperationWithBlock:^{
        [self deliverOnQueueOk:NO timedOut:NO cancelled:YES error:nil];
    }];
}

- (void)URLSession:(NSURLSession*)session
              task:(NSURLSessionTask*)task
willPerformHTTPRedirection:(NSHTTPURLResponse*)response
        newRequest:(NSURLRequest*)request
 completionHandler:(void (^)(NSURLRequest* _Nullable))completionHandler {
    (void)session;
    (void)task;
    (void)response;
    // Never follow redirects when using an explicit loopback HTTP test endpoint.
    if (self.allowHttpLoopback) {
        completionHandler(nil);
        return;
    }
    self.redirectCount += 1;
    NSURL* nextUrl = request.URL;
    NSString* scheme = [nextUrl.scheme lowercaseString];
    if (self.redirectCount > kXdcMaxRedirects || ![scheme isEqualToString:@"https"]) {
        completionHandler(nil);
        return;
    }
    completionHandler(request);
}

- (void)URLSession:(NSURLSession*)session
          dataTask:(NSURLSessionDataTask*)dataTask
didReceiveResponse:(NSURLResponse*)response
 completionHandler:(void (^)(NSURLSessionResponseDisposition))completionHandler {
    (void)session;
    (void)dataTask;
    if ([response isKindOfClass:[NSHTTPURLResponse class]]) {
        self.httpStatus = ((NSHTTPURLResponse*)response).statusCode;
    }
    if (response.expectedContentLength > (long long)kXdcMaxResponseBytes) {
        completionHandler(NSURLSessionResponseCancel);
        [self deliverOnQueueOk:NO timedOut:NO cancelled:NO error:@"Response payload exceeds 2 MiB limit"];
        return;
    }
    completionHandler(NSURLSessionResponseAllow);
}

- (void)URLSession:(NSURLSession*)session
          dataTask:(NSURLSessionDataTask*)dataTask
    didReceiveData:(NSData*)data {
    (void)session;
    if ([self.buffer length] + [data length] > kXdcMaxResponseBytes) {
        [dataTask cancel];
        [self deliverOnQueueOk:NO timedOut:NO cancelled:NO error:@"Response payload exceeds 2 MiB limit"];
        return;
    }
    [self.buffer appendData:data];
}

- (void)URLSession:(NSURLSession*)session
              task:(NSURLSessionTask*)task
didCompleteWithError:(NSError*)error {
    (void)session;
    (void)task;
    if (error) {
        BOOL isTimeout = ([error.domain isEqualToString:NSURLErrorDomain] &&
                          error.code == NSURLErrorTimedOut);
        [self deliverOnQueueOk:NO timedOut:isTimeout cancelled:NO error:[error localizedDescription]];
    } else {
        [self deliverOnQueueOk:YES timedOut:NO cancelled:NO error:nil];
    }
}

@end

void* xdc_mac_http_get_async(const char* urlUtf8,
                             const char* userAgentUtf8,
                             int timeoutMs,
                             int allowHttpLoopback,
                             XdcMacHttpCallback cb,
                             void* userData) {
    @autoreleasepool {
        if (!urlUtf8 || !cb) return NULL;
        NSURL* url = [NSURL URLWithString:[NSString stringWithUTF8String:urlUtf8]];
        if (!url) {
            cb(0, 0, 0, 0, "", 0, "Invalid URL", userData);
            return NULL;
        }

        NSTimeInterval timeoutSec = (timeoutMs > 0) ? ((double)timeoutMs / 1000.0) : 10.0;
        NSURLSessionConfiguration* cfg = [NSURLSessionConfiguration ephemeralSessionConfiguration];
        cfg.timeoutIntervalForRequest = timeoutSec;
        cfg.timeoutIntervalForResource = timeoutSec;
        cfg.requestCachePolicy = NSURLRequestReloadIgnoringLocalCacheData;

        NSOperationQueue* serialQ = [[NSOperationQueue alloc] init];
        serialQ.maxConcurrentOperationCount = 1;
        serialQ.name = @"com.jimmy.jchemdraft.update";

        XdcMacHttpTask* runner = [[XdcMacHttpTask alloc] init];
        runner.callback = cb;
        runner.userData = userData;
        runner.allowHttpLoopback = (allowHttpLoopback != 0);
        runner.buffer = [NSMutableData data];
        runner.serialQueue = serialQ;

        NSURLSession* session = [NSURLSession sessionWithConfiguration:cfg delegate:runner delegateQueue:serialQ];
        runner.session = session;

        NSMutableURLRequest* req = [NSMutableURLRequest requestWithURL:url
                                                           cachePolicy:NSURLRequestReloadIgnoringLocalCacheData
                                                       timeoutInterval:timeoutSec];
        req.HTTPMethod = @"GET";
        [req setValue:@"application/vnd.github+json" forHTTPHeaderField:@"Accept"];
        [req setValue:@"2022-11-28" forHTTPHeaderField:@"X-GitHub-Api-Version"];
        if (userAgentUtf8 && userAgentUtf8[0] != '\0') {
            [req setValue:[NSString stringWithUTF8String:userAgentUtf8] forHTTPHeaderField:@"User-Agent"];
        }

        NSURLSessionDataTask* task = [session dataTaskWithRequest:req];
        runner.dataTask = task;
        [task resume];
        return (__bridge_retained void*)runner;
    }
}

void xdc_mac_http_cancel(void* handle) {
    if (!handle) return;
    @autoreleasepool {
        XdcMacHttpTask* runner = (__bridge_transfer XdcMacHttpTask*)handle;
        [runner cancelRequest];
    }
}

void xdc_mac_http_release(void* handle) {
    if (!handle) return;
    @autoreleasepool {
        XdcMacHttpTask* runner = (__bridge_transfer XdcMacHttpTask*)handle;
        (void)runner;
    }
}

long xdc_mac_pasteboard_change_count(void) {
    @autoreleasepool {
        NSPasteboard* pb = [NSPasteboard generalPasteboard];
        return pb ? (long)[pb changeCount] : -1L;
    }
}

void xdc_mac_flush_clipboard_promises(long expectedChangeCount) {
    @autoreleasepool {
        NSPasteboard* pb = [NSPasteboard generalPasteboard];
        if (!pb) return;
        if (expectedChangeCount >= 0 && (long)[pb changeCount] != expectedChangeCount) return;
        NSArray<NSPasteboardType>* types = [pb types];
        for (NSPasteboardType t in types) {
            if (expectedChangeCount >= 0 && (long)[pb changeCount] != expectedChangeCount) break;
            (void)[pb dataForType:t];
        }
    }
}
