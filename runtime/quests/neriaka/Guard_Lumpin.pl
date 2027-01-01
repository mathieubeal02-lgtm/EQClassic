# The troll for whom Lynuga left Hukulk (grobb/Hukulk.pl). He sends whoever asks to another one, Ratraz.

sub EVENT_SAY {
	if ($text =~ /hail/i) {
		quest::say("Hullo citizen. Me am here to guard you so puts away any wepuns.");
	}
	elsif ($text =~ /ratraz/i) {
		quest::say("Ratraz is dumb troll who werk in dark elf bar. Him tink he smart because dark elves raise him. Tink he know everyting. Him just as stewpid as all us trolls is!");
	}
	elsif ($text =~ /bracers/i) {
		quest::say("Hmm... Me seen green bracers on troll named [Ratraz].");
	}
}
