package com.microsoft.onlineid.internal;

/**
 * Takes the place of the class of this name in the game (PluginClassLoader), for one comparison.
 * The game's Microsoft account library asks for a ticket to Xbox Live and looks for one of the type
 * "urn:passport:compact" in the reply (TokenParser, through equals below). Microsoft now sends it as
 * "urn:passport:delegationcompact", so the library threw the ticket away and the sign-in ended
 * without a word. The rest is as it was.
 */
public class Objects {
    private static final String COMPACT = "urn:passport:compact";
    private static final String DELEGATION_COMPACT = "urn:passport:delegationcompact";

    public static boolean equals(Object a, Object b) {
        return a == b || a != null && (a.equals(b) || DELEGATION_COMPACT.equals(a) && COMPACT.equals(b));
    }

    public static int hashCode(Object object) {
        return object != null ? object.hashCode() : 0;
    }

    public static void verifyArgumentNotNull(Object object, String name) {
        if (object == null) throw new IllegalArgumentException(name + " must not be null.");
    }
}
