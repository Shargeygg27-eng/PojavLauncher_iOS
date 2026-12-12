// Experimental OAuth PKCE client, using official browser login and a loopback callback.
#import <SafariServices/SafariServices.h>
#import "authenticator/BaseAuthenticator.h"
#import <Security/Security.h>
#import <CommonCrypto/CommonDigest.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <unistd.h>
#include <poll.h>
#include <string.h>

static NSString *SSAuthToken;
static NSDictionary *SSGameSession;
static BOOL SSLoginBusy;
static NSString *SSBase64URL(NSData *data) {
    NSString *s = [data base64EncodedStringWithOptions:0];
    return [[[s stringByReplacingOccurrencesOfString:@"+" withString:@"-"] stringByReplacingOccurrencesOfString:@"/" withString:@"_"] stringByReplacingOccurrencesOfString:@"=" withString:@""];
}
static NSString *SSRandom(void) {
    uint8_t bytes[32];
    return SecRandomCopyBytes(kSecRandomDefault, sizeof(bytes), bytes) == errSecSuccess ? SSBase64URL([NSData dataWithBytes:bytes length:sizeof(bytes)]) : nil;
}
@interface SSAuthNoRedirect : NSObject<NSURLSessionTaskDelegate>
@end
@implementation SSAuthNoRedirect
- (void)URLSession:(NSURLSession *)session task:(NSURLSessionTask *)task willPerformHTTPRedirection:(NSHTTPURLResponse *)response newRequest:(NSURLRequest *)request completionHandler:(void (^)(NSURLRequest *))completionHandler { completionHandler(nil); }
@end
static NSDictionary *SSAuthJSON(NSURLSession *s, NSString *url, NSDictionary *body, NSString *token, NSString **error) {
    NSMutableURLRequest *r = [NSMutableURLRequest requestWithURL:[NSURL URLWithString:url]];
    r.HTTPMethod = @"POST"; r.timeoutInterval = 30;
    [r setValue:@"application/json" forHTTPHeaderField:@"Accept"];
    if (body) { r.HTTPBody = [NSJSONSerialization dataWithJSONObject:body options:0 error:nil]; [r setValue:@"application/json" forHTTPHeaderField:@"Content-Type"]; }
    if (token) [r setValue:[@"Bearer " stringByAppendingString:token] forHTTPHeaderField:@"Authorization"];
    dispatch_semaphore_t sem = dispatch_semaphore_create(0);
    __block NSDictionary *result; __block NSString *failure;
    NSURLSessionDataTask *task = [s dataTaskWithRequest:r completionHandler:^(NSData *data, NSURLResponse *response, NSError *err) {
        NSInteger status = [response isKindOfClass:NSHTTPURLResponse.class] ? ((NSHTTPURLResponse *)response).statusCode : 0;
        if (err || status < 200 || status >= 300) failure = [NSString stringWithFormat:@"Authorization request failed (HTTP %ld).", (long)status];
        else if (data.length > 1024*1024) failure = @"Unexpected response size.";
        else { id obj = [NSJSONSerialization JSONObjectWithData:data ?: NSData.data options:0 error:nil]; if ([obj isKindOfClass:NSDictionary.class]) result = obj; else failure = @"Unknown authorization response format."; }
        dispatch_semaphore_signal(sem);
    }];
    [task resume];
    if (dispatch_semaphore_wait(sem,dispatch_time(DISPATCH_TIME_NOW,35*NSEC_PER_SEC))) { [task cancel]; *error=@"Authorization timed out."; return nil; }
    *error=failure; return result;
}
static void SSAuthFinish(UIViewController *vc, SFSafariViewController *browser, NSString *message, void (^done)(BOOL), BOOL success) {
    dispatch_async(dispatch_get_main_queue(), ^{
        SSLoginBusy=NO;
        void (^show)(void) = ^{
            UIAlertController *a=[UIAlertController alertControllerWithTitle:@"StealthSurf" message:message preferredStyle:UIAlertControllerStyleAlert];
            [a addAction:[UIAlertAction actionWithTitle:@"OK" style:UIAlertActionStyleDefault handler:^(UIAlertAction *action){if(done)done(success);}]];
            [vc presentViewController:a animated:YES completion:nil];
        };
        if (vc.presentedViewController == browser) [browser dismissViewControllerAnimated:YES completion:show]; else show();
    });
}
static void SSLogin(UIViewController *vc, void (^done)(BOOL)) {
    if (SSLoginBusy) return;
    NSString *verifier=SSRandom(), *state=SSRandom();
    if (!verifier || !state) return;
    int fd=socket(AF_INET,SOCK_STREAM,0);
    if(fd<0) return;
    struct sockaddr_in addr={0}; addr.sin_len=sizeof(addr); addr.sin_family=AF_INET; addr.sin_addr.s_addr=htonl(INADDR_LOOPBACK); addr.sin_port=0;
    socklen_t len=sizeof(addr);
    if(bind(fd,(struct sockaddr *)&addr,sizeof(addr)) || listen(fd,4) || getsockname(fd,(struct sockaddr *)&addr,&len)) { close(fd); return; }
    NSString *redirect=[NSString stringWithFormat:@"http://127.0.0.1:%u/callback",ntohs(addr.sin_port)];
    unsigned char hash[CC_SHA256_DIGEST_LENGTH]; NSData *v=[verifier dataUsingEncoding:NSUTF8StringEncoding]; CC_SHA256(v.bytes,(CC_LONG)v.length,hash);
    NSString *challenge=SSBase64URL([NSData dataWithBytes:hash length:sizeof(hash)]);
    NSURLComponents *u=[NSURLComponents componentsWithString:@"https://console.stealthsurf.net/auth/connect"];
    u.queryItems=@[[NSURLQueryItem queryItemWithName:@"client_id" value:@"stealthsurf-minecraft"],[NSURLQueryItem queryItemWithName:@"code_challenge" value:challenge],[NSURLQueryItem queryItemWithName:@"code_challenge_method" value:@"S256"],[NSURLQueryItem queryItemWithName:@"redirect_uri" value:redirect],[NSURLQueryItem queryItemWithName:@"state" value:state]];
    SFSafariViewController *browser=[[SFSafariViewController alloc]initWithURL:u.URL];
    SSLoginBusy=YES; SSAuthToken=nil; SSGameSession=nil;
    [vc presentViewController:browser animated:YES completion:nil];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED,0), ^{
        NSString *code=nil;
        NSDate *deadline=[NSDate dateWithTimeIntervalSinceNow:180];
        while ([deadline timeIntervalSinceNow]>0 && !code) {
            struct pollfd p={fd,POLLIN,0}; if(poll(&p,1,1000)<=0)continue;
            int c=accept(fd,NULL,NULL); if(c<0)continue;
            struct timeval tv={2,0}; setsockopt(c,SOL_SOCKET,SO_RCVTIMEO,&tv,sizeof(tv)); int yes=1;setsockopt(c,SOL_SOCKET,SO_NOSIGPIPE,&yes,sizeof(yes));
            NSMutableData *req=[NSMutableData data]; char buf[2048];
            while(req.length<16384){ssize_t n=recv(c,buf,sizeof(buf),0);if(n<=0)break;[req appendBytes:buf length:n];if([req rangeOfData:[@"\r\n\r\n" dataUsingEncoding:NSUTF8StringEncoding] options:0 range:NSMakeRange(0,req.length)].location!=NSNotFound)break;}
            NSString *raw=[[NSString alloc]initWithData:req encoding:NSUTF8StringEncoding];
            NSArray *line=[[[raw componentsSeparatedByString:@"\r\n"] firstObject] componentsSeparatedByString:@" "];
            if(line.count==3 && [line[0] isEqualToString:@"GET"] && [line[1] hasPrefix:@"/callback?"]){
                NSURLComponents *q=[NSURLComponents componentsWithString:[@"http://127.0.0.1" stringByAppendingString:line[1]]];
                NSMutableDictionary *params=[NSMutableDictionary dictionary]; BOOL duplicate=NO;
                for(NSURLQueryItem *item in q.queryItems){if(params[item.name])duplicate=YES;params[item.name]=item.value ?: @"";}
                if(!duplicate && [params[@"state"] isEqualToString:state] && [params[@"code"] length]>0 && [params[@"code"] length]<8192 && !params[@"error"])code=params[@"code"];
            }
            const char *reply=code?"HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nCache-Control: no-store\r\nReferrer-Policy: no-referrer\r\nConnection: close\r\nContent-Length: 29\r\n\r\nReturn to TechnoMagic client.":"HTTP/1.1 400 Bad Request\r\nConnection: close\r\nContent-Length: 0\r\n\r\n";
            send(c,reply,strlen(reply),0);close(c);
        }
        close(fd);
        if(!code){SSAuthFinish(vc,browser,@"Login canceled or callback timed out.",done,NO);return;}
        NSURLSessionConfiguration *cfg=NSURLSessionConfiguration.ephemeralSessionConfiguration;cfg.HTTPShouldSetCookies=NO;cfg.URLCache=nil;
        NSURLSession *session=[NSURLSession sessionWithConfiguration:cfg delegate:[SSAuthNoRedirect new] delegateQueue:nil];
        NSString *err=nil;
        NSDictionary *tokens=SSAuthJSON(session,@"https://api.production.stealthsurfconnectivity.net/auth/connect/token",@{@"grant_type":@"authorization_code",@"code":code,@"code_verifier":verifier,@"client_id":@"stealthsurf-minecraft",@"redirect_uri":redirect},nil,&err);
        NSString *token=tokens[@"access_token"];
        if(![token isKindOfClass:NSString.class]||!token.length){[session finishTasksAndInvalidate];SSAuthFinish(vc,browser,err?:@"No account token returned.",done,NO);return;}
        NSDictionary *game=SSAuthJSON(session,@"https://mc.stealthsurf.net/api/launcher/session",nil,token,&err);
        [session finishTasksAndInvalidate];
        if(![game[@"allowed"] isKindOfClass:NSNumber.class]||![game[@"allowed"] boolValue]||![game[@"yggdrasilAccessToken"] isKindOfClass:NSString.class]||![game[@"yggdrasilAccessToken"] length]||![game[@"uuid"] isKindOfClass:NSString.class]){
            SSAuthFinish(vc,browser,err?:@"Server did not return an authorized Minecraft session.",done,NO);return;
        }
        NSString *nick=game[@"nickname"], *uuid=game[@"uuid"], *agentURL=game[@"yggdrasilUrl"], *mcToken=game[@"yggdrasilAccessToken"];
        NSURL *authURL=[agentURL isKindOfClass:NSString.class]?[NSURL URLWithString:agentURL]:nil;
        if (![nick isKindOfClass:NSString.class] || ![nick length] || [nick length]>16 || [nick rangeOfCharacterFromSet:[[NSCharacterSet characterSetWithCharactersInString:@"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_"] invertedSet]].location!=NSNotFound ||
            ![uuid isKindOfClass:NSString.class] || ![[NSUUID alloc]initWithUUIDString:uuid.length==32?[NSString stringWithFormat:@"%@-%@-%@-%@-%@",[uuid substringWithRange:NSMakeRange(0,8)],[uuid substringWithRange:NSMakeRange(8,4)],[uuid substringWithRange:NSMakeRange(12,4)],[uuid substringWithRange:NSMakeRange(16,4)],[uuid substringFromIndex:20]]:uuid] ||
            ![authURL.scheme isEqualToString:@"https"] || ![authURL.host.lowercaseString isEqualToString:@"mc.stealthsurf.net"] || authURL.user || authURL.password || (authURL.port && authURL.port.integerValue!=443) || authURL.query || authURL.fragment || ![authURL.path hasPrefix:@"/yggdrasil"] ||
            [mcToken rangeOfCharacterFromSet:NSCharacterSet.controlCharacterSet].location!=NSNotFound) {
            SSAuthFinish(vc,browser,@"Game account fields or authentication service not recognized.",done,NO);return;
        }
        dispatch_async(dispatch_get_main_queue(),^{
            SSAuthToken=[token copy];SSGameSession=[game copy];
            BaseAuthenticator *account=[BaseAuthenticator new];
            account.authData=[@{@"username":nick,@"profileId":uuid,@"accessToken":mcToken,@"stealthSurf":@YES,@"yggdrasilUrl":agentURL,@"xboxGamertag":@"StealthSurf"} mutableCopy];
            BaseAuthenticator.current=account;
        });
        NSString *host=[game[@"serverHost"] isKindOfClass:NSString.class]?game[@"serverHost"]:@"mc.stealthsurf.net";
        NSString *port=[game[@"serverPort"] isKindOfClass:NSNumber.class]?[game[@"serverPort"] stringValue]:@"";
        SSAuthFinish(vc,browser,[NSString stringWithFormat:@"Official game session received for %@. Server: %@%@%@. Install the verified pack and Forge before joining.",nick,host,port.length?@":":@"",port],done,YES);
    });
}
