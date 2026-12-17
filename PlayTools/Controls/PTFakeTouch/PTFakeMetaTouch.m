//
//  PTFakeMetaTouch.m
//  PTFakeTouch
//
//  Created by PugaTang on 16/4/20.
//  Copyright © 2016年 PugaTang. All rights reserved.
//

#import "PTFakeMetaTouch.h"
#import "UITouch-KIFAdditions.h"
#import "UIApplication+Private.h"
#import "UIEvent+Private.h"
#import "CoreFoundation/CFRunLoop.h"
#import <stdatomic.h>
#include <dlfcn.h>
#include <string.h>

static NSMutableArray *livingTouchAry;
atomic_ullong reusageMask = ATOMIC_VAR_INIT(0);
static CFRunLoopSourceRef source;
static CGPoint pendingMovePoints[64];
static BOOL hasPendingMove[64];

NSLock *lock;

void eventSendCallback(void* info) {
    UIEvent *event = [[UIApplication sharedApplication] _touchesEvent];
    [event _clearTouches];
    // Step1: copy touches and record began touches and mark recyclable touches
    NSMutableIndexSet *begunTouchIndices = [[NSMutableIndexSet alloc] init];
    [lock lock];
    [livingTouchAry enumerateObjectsUsingBlock:^(UITouch *aTouch, NSUInteger idx, BOOL *stop) {
        switch (aTouch.phase) {
            case UITouchPhaseEnded:
            case UITouchPhaseCancelled:
                // set this bit to 1
                atomic_fetch_or(&reusageMask, 1ull<<idx);
                if (idx < 64) {
                    hasPendingMove[idx] = NO;
                }
                break;
            case UITouchPhaseBegan:
                [begunTouchIndices addIndex:idx];
                break;
            default:
                break;
        }
        [event _addTouch:aTouch forDelayedDelivery:NO];
    }];
    [lock unlock];

    // Step2: send event
    [[UIApplication sharedApplication] sendEvent:event];

    // Step 3: change "began" touches to "moved" and flush any pending moved location
    // Do not let a "began" appear twice on a point, and never drop startup micro-moves.
    __block BOOL needsResignal = NO;
    [lock lock];
    [begunTouchIndices enumerateIndexesUsingBlock:^(NSUInteger idx, BOOL *stop) {
        if (idx >= [livingTouchAry count]) {
            return;
        }
        UITouch *touch = [livingTouchAry objectAtIndex:idx];
        // Strict lock order: `lock` -> `@synchronized(touch)`
        @synchronized (touch) {
            if ([touch phase] == UITouchPhaseBegan) {
                if (idx < 64 && hasPendingMove[idx]) {
                    [touch setLocationInWindow:pendingMovePoints[idx]];
                    hasPendingMove[idx] = NO;
                    needsResignal = YES;
                }
                [touch setPhaseAndUpdateTimestamp:UITouchPhaseMoved];
            }
        }
    }];
    [lock unlock];

    if (needsResignal) {
        CFRunLoopSourceSignal(source);
        CFRunLoopWakeUp(CFRunLoopGetMain());
    }
}

@implementation PTFakeMetaTouch

+ (void)load {
    livingTouchAry = [[NSMutableArray alloc] init];
    memset(hasPendingMove, 0, sizeof(hasPendingMove));
    CFRunLoopSourceContext context;
    memset(&context, 0, sizeof(CFRunLoopSourceContext));
    context.perform = eventSendCallback;
    lock = [[NSLock alloc] init];
    // content of context is copied
    source = CFRunLoopSourceCreate(NULL, -2, &context);
    CFRunLoopRef loop = CFRunLoopGetMain();
    CFRunLoopAddSource(loop, source, kCFRunLoopCommonModes);
}

+ (NSInteger)fakeTouchId: (NSInteger)pointId AtPoint: (CGPoint)point withTouchPhase: (UITouchPhase)phase inWindow: (UIWindow*)window onView:(UIView*)view {
    UITouch* touch = NULL;
    // respect the semantics of touch phase, allocate new touch on touch began.
    if(phase == UITouchPhaseBegan) {
        touch = [[UITouch alloc] initAtPoint:point inWindow:window onView:view];
        // Find and clear any 1 bit if possible
        if(atomic_load(&reusageMask) == 0){
            [lock lock];
            pointId = [livingTouchAry count];
        }else{
            // reuse previous ID
            pointId = 0;
            // It is guanranteed other thread only "set" but not "clear" bit
            // So this is safe even if mask changes around here
            while( !(atomic_load(&reusageMask) & (1ull<<pointId)) ){
                pointId++;
            }
            // issue: this could fail if not atomic
            // How:
            // 1. Other thread read
            // 2. This thread read and write
            // 3. Other thread write
            [lock lock];
            atomic_fetch_and(&reusageMask, ~(1ull<<pointId));
            // These must be locked together, because otherwise
            // After we occupy this id, other thread may release it again,
            // before we actually replace the UITouch
        }
        [livingTouchAry setObject:touch atIndexedSubscript:pointId];
        if (pointId >= 0 && pointId < 64) {
            hasPendingMove[pointId] = NO;
        }
        [lock unlock];
    } else {
        BOOL deferredMove = NO;
        BOOL isEnded = NO;
        [lock lock];
        touch = [livingTouchAry objectAtIndex:pointId];
        // Strict lock order: `lock` -> `@synchronized(touch)`
        @synchronized (touch) {
            if (touch.phase == UITouchPhaseBegan && phase == UITouchPhaseMoved) {
                // Previous touch began event not yet captured by runloop.
                // Queue latest location so eventSendCallback delivers it right after Began.
                if (pointId >= 0 && pointId < 64) {
                    pendingMovePoints[pointId] = point;
                    hasPendingMove[pointId] = YES;
                }
                deferredMove = YES;
            } else {
                if ((phase == UITouchPhaseEnded || phase == UITouchPhaseCancelled) && pointId >= 0 && pointId < 64) {
                    hasPendingMove[pointId] = NO;
                }
                [touch setLocationInWindow:point];
                [touch setPhaseAndUpdateTimestamp:phase];
                UITouchPhase actualPhase = [touch phase];
                isEnded = (actualPhase == UITouchPhaseEnded || actualPhase == UITouchPhaseCancelled);
            }
        }
        [lock unlock];
        CFRunLoopSourceSignal(source);
        CFRunLoopWakeUp(CFRunLoopGetMain());
        if (deferredMove) {
            return pointId;
        }
        return isEnded ? -1 : pointId;
    }
    CFRunLoopSourceSignal(source);
    CFRunLoopWakeUp(CFRunLoopGetMain());
    return pointId;
}
@end
