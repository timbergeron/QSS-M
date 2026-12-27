/*
Copyright (C) 2007-2008 Kristian Duske

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

*/

#import "QuakeArguments.h"
#import "QuakeArgument.h"

@implementation QuakeArguments

- (id)init {
    self = [super init];
    if (!self)
        return nil;
    
    quakeArgs = [[NSMutableArray alloc] init];
    return self;
}

/* Decode as UTF-8, which is what the shell, Finder and the engine use. Bytes
   that are not valid UTF-8 still have to become something, so map them 1:1. */
static NSString *QuakeStringFromArgument(const char *arg) {
    NSString *string = [NSString stringWithUTF8String:arg];

    if (string == nil)
        string = [NSString stringWithCString:arg encoding:NSISOLatin1StringEncoding];
    return string != nil ? string : @"";
}

- (void)addWords:(NSArray *)words {
    NSUInteger i;

    for (i = 0; i < [words count]; i++) {
        NSString *current = [words objectAtIndex:i];
        NSString *next = (i + 1 < [words count]) ? [words objectAtIndex:i + 1] : nil;

        /* An empty word is a value too: +hostname "" */
        if (next != nil && ![next hasPrefix:@"-"] && ![next hasPrefix:@"+"]) {
            [self addArgument:current withValue:next];
            i++;
        } else {
            [self addArgument:current];
        }
    }
}

- (id)initWithArguments:(char **)argv count:(int)argc {
    NSMutableArray *words;
    int i;

    self = [self init];
    if (!self)
        return nil;

    words = [NSMutableArray array];
    for (i = 0; i < argc && argv[i]; i++)
        [words addObject:QuakeStringFromArgument(argv[i])];
    [self addWords:words];

    return self;
}

+ (NSArray *)wordsFromString:(NSString *)args {
    NSCharacterSet *whitespace = [NSCharacterSet whitespaceAndNewlineCharacterSet];
    NSMutableArray *words = [NSMutableArray array];
    NSMutableString *word = nil;
    BOOL quoted = NO;
    NSUInteger i;

    for (i = 0; i < [args length]; i++) {
        const unichar c = [args characterAtIndex:i];

        if (!quoted && [whitespace characterIsMember:c]) {
            if (word != nil)
                [words addObject:word];
            word = nil;
            continue;
        }

        // A quote starts a word even when nothing follows it, so "" survives.
        if (word == nil)
            word = [NSMutableString string];

        if (c == '\\' && i + 1 < [args length] && [args characterAtIndex:i + 1] == '"') {
            [word appendString:@"\""];
            i++;
        } else if (c == '"')
            quoted = !quoted;
        else
            [word appendString:[NSString stringWithCharacters:&c length:1]];
    }
    if (word != nil)
        [words addObject:word];

    return words;
}

/* The reverse of wordsFromString:, quoting only the words that need it. */
+ (NSString *)stringFromWords:(NSArray *)words {
    NSCharacterSet *whitespace = [NSCharacterSet whitespaceAndNewlineCharacterSet];
    NSMutableArray *quoted = [NSMutableArray array];

    for (NSString *word in words) {
        NSString *escaped = [word stringByReplacingOccurrencesOfString:@"\"" withString:@"\\\""];

        if ([word length] == 0 || [word rangeOfCharacterFromSet:whitespace].location != NSNotFound)
        {
            /* A backslash right before the closing quote would escape it, so
               trailing ones go after it. */
            NSUInteger end = [escaped length];

            while (end > 0 && [escaped characterAtIndex:end - 1] == '\\')
                end--;
            escaped = [NSString stringWithFormat:@"\"%@\"%@", [escaped substringToIndex:end],
                       [escaped substringFromIndex:end]];
        }
        [quoted addObject:escaped];
    }
    return [quoted componentsJoinedByString:@" "];
}

- (void)parseArguments:(NSString *)args {
    [quakeArgs removeAllObjects];
    [self addWords:[QuakeArguments wordsFromString:args]];
}

- (void)appendArguments:(QuakeArguments *)other {
    if (other != nil)
        [quakeArgs addObjectsFromArray:other->quakeArgs];
}

- (NSArray *)words {
    NSMutableArray *words = [NSMutableArray array];

    for (QuakeArgument *argument in quakeArgs) {
        [words addObject:[argument name]];
        if ([argument hasValue])
            [words addObject:[argument value]];
    }
    return words;
}

- (void)addArgument:(NSString *)name {
    QuakeArgument *argument = [[QuakeArgument alloc] initWithArgument:name];
    [quakeArgs addObject:argument];
    
    [argument release];
}

- (void)addArgument:(NSString *)name withValue:(NSString *)value {
    QuakeArgument *argument = [[QuakeArgument alloc] initWithArgument:name andValue:value];
    [quakeArgs addObject:argument];
    
    [argument release];
}

- (void)setArgument:(NSString *)name withValue:(NSString *)value {
    [self removeArgument:name];
    [self addArgument:name withValue:value];
}

- (void)removeArgument:(NSString *)arg {
    QuakeArgument *argument;

    /* quakeArgs holds QuakeArgument objects, so removeObject: with the name
       string matched nothing and silently left the argument in place. */
    while ((argument = [self argument:arg]) != nil)
        [quakeArgs removeObjectIdenticalTo:argument];
}

- (QuakeArgument *)argument:(NSString *)name {
    NSEnumerator *enumerator = [quakeArgs objectEnumerator];
    QuakeArgument *argument;

    while ((argument = [enumerator nextObject])) {
        if ([name isEqualToString:[argument name]])
            return argument;
    }
    
    return nil;
}

- (int)count {
    return (int)[[self words] count];
}

- (void)setArguments:(char **)args {
    int i = 0;

    for (NSString *word in [self words])
        args[i++] = (char *)[word UTF8String];
}

- (NSString *)description {
    return [[self words] componentsJoinedByString:@" "];
}

- (void) dealloc {
    [quakeArgs release];
    [super dealloc];
}


@end
