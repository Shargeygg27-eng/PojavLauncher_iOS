// Experimental unofficial integration. No authentication bypass.
#import <UIKit/UIKit.h>
#import <CommonCrypto/CommonDigest.h>
#include <stdlib.h>

@interface SSPNoRedirect : NSObject <NSURLSessionTaskDelegate>
@end
@implementation SSPNoRedirect
- (void)URLSession:(NSURLSession *)s task:(NSURLSessionTask *)t willPerformHTTPRedirection:(NSHTTPURLResponse *)r newRequest:(NSURLRequest *)q completionHandler:(void (^)(NSURLRequest *))done {
    done(nil);
}
@end

static BOOL SSPAllowed(NSURL *u) {
    return [u.scheme.lowercaseString isEqualToString:@"https"] &&
        !u.user && !u.password && (!u.port || u.port.integerValue == 443) &&
        [@[@"mc.stealthsurf.net", @"cdn.stealthsurf.io"] containsObject:u.host.lowercaseString ?: @""];
}
static BOOL SSPSafePath(NSString *p) {
    if (![p isKindOfClass:NSString.class] || !p.length || p.length > 1024) return NO;
    NSCharacterSet *bad = [NSCharacterSet characterSetWithCharactersInString:@"\\:%?#"];
    for (NSString *part in [p componentsSeparatedByString:@"/"]) {
        if (!part.length || [part hasPrefix:@"."] || [part rangeOfCharacterFromSet:bad].location != NSNotFound ||
            [part rangeOfCharacterFromSet:NSCharacterSet.controlCharacterSet].location != NSNotFound) return NO;
    }
    return YES;
}
static NSString *SSPDigest(NSURL *u) {
    NSInputStream *stream = [NSInputStream inputStreamWithURL:u];
    [stream open];
    CC_SHA256_CTX ctx; CC_SHA256_Init(&ctx);
    uint8_t buf[65536]; NSInteger n;
    while ((n = [stream read:buf maxLength:sizeof(buf)]) > 0) CC_SHA256_Update(&ctx, buf, (CC_LONG)n);
    [stream close];
    if (n < 0) return nil;
    unsigned char hash[CC_SHA256_DIGEST_LENGTH]; CC_SHA256_Final(hash, &ctx);
    NSMutableString *hex = [NSMutableString string];
    for (int i=0; i<CC_SHA256_DIGEST_LENGTH; i++) [hex appendFormat:@"%02x", hash[i]];
    return hex;
}
static void SSPAlert(UIViewController *vc, NSString *message) {
    dispatch_async(dispatch_get_main_queue(), ^{
        UIAlertController *a = [UIAlertController alertControllerWithTitle:@"TechnoMagic (experimental)" message:message preferredStyle:UIAlertControllerStyleAlert];
        [a addAction:[UIAlertAction actionWithTitle:@"OK" style:UIAlertActionStyleCancel handler:nil]];
        [vc presentViewController:a animated:YES completion:nil];
    });
}
// Call only from a background queue. Download to a newly created local staging file.
// No credentials are accepted or sent in this experimental public-manifest probe.
static NSString *SSPFetch(NSURLSession *s, NSURL *url, NSURL *destination, unsigned long long limit, NSString *token) {
    if (!SSPAllowed(url)) return @"Unapproved HTTPS origin.";
    dispatch_semaphore_t sem = dispatch_semaphore_create(0);
    __block NSString *failure = nil;
    NSMutableURLRequest *request = [NSMutableURLRequest requestWithURL:url];
    if (token.length && [url.host.lowercaseString isEqualToString:@"mc.stealthsurf.net"]) [request setValue:[@"Bearer " stringByAppendingString:token] forHTTPHeaderField:@"Authorization"];
    NSURLSessionDownloadTask *task = [s downloadTaskWithRequest:request completionHandler:^(NSURL *tmp, NSURLResponse *res, NSError *err) {
        NSInteger status = [res isKindOfClass:NSHTTPURLResponse.class] ? ((NSHTTPURLResponse *)res).statusCode : 0;
        if (err) failure = err.localizedDescription;
        else if (status == 401 || status == 403) failure = [NSString stringWithFormat:@"HTTP %ld: official authorization required. No account bypass attempted.", (long)status];
        else if (status != 200 || !SSPAllowed(res.URL) || !tmp) failure = [NSString stringWithFormat:@"Unexpected response (HTTP %ld).", (long)status];
        else {
            NSFileManager *fm = NSFileManager.defaultManager;
            NSNumber *size = [fm attributesOfItemAtPath:tmp.path error:nil][NSFileSize];
            NSError *moveError = nil;
            if (!size || size.unsignedLongLongValue > limit) failure = @"File size limit exceeded.";
            else if (![fm moveItemAtURL:tmp toURL:destination error:&moveError]) failure = moveError.localizedDescription ?: @"Could not save file.";
        }
        dispatch_semaphore_signal(sem);
    }];
    [task resume];
    if (dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 300 * NSEC_PER_SEC))) {
        [task cancel];
        return @"Download timed out.";
    }
    return failure;
}
static NSString *SSPInstall(NSURLSession *session, NSString *token) {
    NSFileManager *fm = NSFileManager.defaultManager;
    const char *home = getenv("POJAV_HOME");
    if (!home) return @"Pojav home not available.";
    NSURL *instances = [[NSURL fileURLWithPath:@(home) isDirectory:YES] URLByAppendingPathComponent:@"instances" isDirectory:YES];
    NSError *err = nil;
    if (![fm createDirectoryAtURL:instances withIntermediateDirectories:YES attributes:nil error:&err]) return err.localizedDescription;
    NSNumber *isLink = nil;
    if (![instances getResourceValue:&isLink forKey:NSURLIsSymbolicLinkKey error:&err] || isLink.boolValue) return @"Invalid instances directory.";
    NSURL *target = [instances URLByAppendingPathComponent:@"TechnoMagic" isDirectory:YES];
    if ([fm fileExistsAtPath:target.path] || [fm destinationOfSymbolicLinkAtPath:target.path error:nil]) return @"TechnoMagic already exists; no files changed.";
    NSURL *stage = [instances URLByAppendingPathComponent:[@".TechnoMagic-" stringByAppendingString:NSUUID.UUID.UUIDString] isDirectory:YES];
    if (![fm createDirectoryAtURL:stage withIntermediateDirectories:NO attributes:nil error:&err]) return err.localizedDescription;
    NSString *failure = nil;
    @try {
        NSURL *manifestPath = [stage URLByAppendingPathComponent:@".manifest"];
        failure = SSPFetch(session, [NSURL URLWithString:@"https://mc.stealthsurf.net/api/launcher/manifest"], manifestPath, 16*1024*1024, token);
        if (failure) return failure;
        NSData *bytes = [NSData dataWithContentsOfURL:manifestPath];
        id obj = bytes ? [NSJSONSerialization JSONObjectWithData:bytes options:0 error:nil] : nil;
        if (![obj isKindOfClass:NSDictionary.class]) return @"Manifest format not recognized; API schema needs confirmation.";
        NSDictionary *manifest = obj;
        NSArray *files = manifest[@"files"];
        NSString *baseString = manifest[@"filesBaseUrl"];
        NSString *forge = manifest[@"forgeVersion"];
        if (![files isKindOfClass:NSArray.class] || files.count == 0 || files.count > 10000 ||
            ![baseString isKindOfClass:NSString.class] || ![forge isKindOfClass:NSString.class] ||
            ![@[@"10.13.4.1614",@"1.7.10-10.13.4.1614",@"1.7.10-10.13.4.1614-1.7.10"] containsObject:forge]) return @"Unsupported manifest or Forge version.";
        NSURL *base = [NSURL URLWithString:baseString];
        if (!SSPAllowed(base) || base.query || base.fragment) return @"Invalid file origin.";
        NSDictionary *agent = manifest[@"authlibInjector"];
        NSString *agentPath = [agent isKindOfClass:NSDictionary.class] ? agent[@"urlPath"] : nil;
        NSString *agentHash = [agent isKindOfClass:NSDictionary.class] ? agent[@"sha256"] : nil;
        if (!SSPSafePath(agentPath) || ![agentHash isKindOfClass:NSString.class] || agentHash.length != 64 ||
            [agentHash rangeOfCharacterFromSet:[[NSCharacterSet characterSetWithCharactersInString:@"0123456789abcdefABCDEF"] invertedSet]].location != NSNotFound) return @"Authlib Injector manifest entry not recognized.";
        NSURL *agentRemote = base;
        for (NSString *part in [agentPath componentsSeparatedByString:@"/"]) agentRemote = [agentRemote URLByAppendingPathComponent:part];
        NSURL *agentLocal = [stage URLByAppendingPathComponent:@"authlib-injector.jar"];
        failure = SSPFetch(session, agentRemote, agentLocal, 32ULL*1024*1024, token);
        if (failure) return failure;
        if (![SSPDigest(agentLocal) isEqualToString:agentHash.lowercaseString]) return @"Authlib Injector checksum mismatch.";
        NSMutableSet *seen = [NSMutableSet set];
        NSMutableArray *plan = [NSMutableArray array];
        NSArray *roots = @[@"mods",@"config",@"scripts",@"resourcepacks",@"shaderpacks",@"resources"];
        for (id item in files) {
            if (![item isKindOfClass:NSDictionary.class]) return @"Invalid file entry.";
            NSDictionary *f = item;
            if (f[@"optionalModId"] && f[@"optionalModId"] != NSNull.null) continue;
            NSString *p = f[@"path"], *relative = f[@"urlPath"], *hash = f[@"sha256"];
            if (!SSPSafePath(p) || !SSPSafePath(relative) || ![hash isKindOfClass:NSString.class] || hash.length != 64 ||
                [hash rangeOfCharacterFromSet:[[NSCharacterSet characterSetWithCharactersInString:@"0123456789abcdefABCDEF"] invertedSet]].location != NSNotFound) return @"Invalid manifest path or digest.";
            NSArray *parts = [p componentsSeparatedByString:@"/"];
            if (parts.count < 2 || ![roots containsObject:parts.firstObject]) return @"Unsupported manifest file directory.";
            NSString *key = p.precomposedStringWithCanonicalMapping.lowercaseString;
            if ([seen containsObject:key]) return @"Duplicate manifest path.";
            [seen addObject:key];
            NSURL *url = base;
            for (NSString *part in [relative componentsSeparatedByString:@"/"]) url = [url URLByAppendingPathComponent:part];
            if (!SSPAllowed(url)) return @"Invalid file URL.";
            [plan addObject:@{@"path":p,@"url":url,@"hash":hash.lowercaseString}];
        }
        if (!plan.count) return @"No required files in manifest.";
        unsigned long long total = 0;
        for (NSDictionary *file in plan) {
            NSURL *out = [stage URLByAppendingPathComponent:file[@"path"]];
            if (![fm createDirectoryAtURL:[out URLByDeletingLastPathComponent] withIntermediateDirectories:YES attributes:nil error:&err]) return err.localizedDescription;
            failure = SSPFetch(session, file[@"url"], out, 512ULL*1024*1024, token);
            if (failure) return failure;
            unsigned long long size = [fm attributesOfItemAtPath:out.path error:nil][NSFileSize] ? [[fm attributesOfItemAtPath:out.path error:nil][NSFileSize] unsignedLongLongValue] : 0;
            total += size;
            if (total > 4ULL*1024*1024*1024 || ![SSPDigest(out) isEqualToString:file[@"hash"]]) return @"File integrity or pack size check failed.";
        }
        [fm removeItemAtURL:manifestPath error:nil];
        NSDictionary *profile = @{@"profiles":@{@"TechnoMagic":@{@"name":@"TechnoMagic",@"lastVersionId":@"1.7.10-Forge10.13.4.1614-1.7.10"}},@"selectedProfile":@"TechnoMagic"};
        NSData *profileData = [NSJSONSerialization dataWithJSONObject:profile options:NSJSONWritingPrettyPrinted error:&err];
        if (!profileData || ![profileData writeToURL:[stage URLByAppendingPathComponent:@"launcher_profiles.json"] options:NSDataWritingAtomic error:&err]) return err.localizedDescription ?: @"Profile write failed.";
        if (![fm moveItemAtURL:stage toURL:target error:&err]) return err.localizedDescription;
        return [NSString stringWithFormat:@"Verified %lu files. Select TechnoMagic in Game Directory. Forge installation still required. Use StealthSurf Login and the TechnoMagic instance to join.", (unsigned long)plan.count];
    } @finally {
        if ([fm fileExistsAtPath:stage.path]) [fm removeItemAtURL:stage error:nil];
    }
}
static void SSPShow(UIViewController *vc) {
    UIAlertController *a = [UIAlertController alertControllerWithTitle:@"TechnoMagic (experimental)" message:@"Download verified files into a separate instance. Sign in through StealthSurf Login first for an authorized manifest. No passwords are requested." preferredStyle:UIAlertControllerStyleAlert];
    [a addAction:[UIAlertAction actionWithTitle:@"Official site" style:UIAlertActionStyleDefault handler:^(UIAlertAction *action) {
        [UIApplication.sharedApplication openURL:[NSURL URLWithString:@"https://mc.stealthsurf.net/"] options:@{} completionHandler:nil];
    }]];
    [a addAction:[UIAlertAction actionWithTitle:@"Check and download" style:UIAlertActionStyleDefault handler:^(UIAlertAction *action) {
        NSString *token = [SSAuthToken copy];
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
            NSURLSessionConfiguration *cfg = NSURLSessionConfiguration.ephemeralSessionConfiguration;
            cfg.HTTPShouldSetCookies = NO; cfg.URLCache = nil; cfg.timeoutIntervalForResource = 300;
            NSURLSession *session = [NSURLSession sessionWithConfiguration:cfg delegate:[SSPNoRedirect new] delegateQueue:nil];
            NSString *result = SSPInstall(session, token);
            [session finishTasksAndInvalidate];
            SSPAlert(vc, result ?: @"Unknown error.");
        });
    }]];
    [a addAction:[UIAlertAction actionWithTitle:@"Cancel" style:UIAlertActionStyleCancel handler:nil]];
    [vc presentViewController:a animated:YES completion:nil];
}
