# Yiz Pon, the collector on the run (Hollow Skull). "What beasts?" gives the letter to his brother (18010) and brings the
# Splitpaw assassin from the north-east corner of the zone: it hunts him and carries the Hollow Skull (17013).
# Then: Hyrill Pon (freportw) reads the letter, Lynuga (innothule) has the Large Ruby (13986), Kurrpok (paw) the Ruby
# Pendant (13985); both in the skull make the Jeweled Skull (13987): sql/patches/045_hollow_skull.sql.
# The words and the order are those the players wrote down. He can be asked again while he lives: each time one more assassin.

my ($hunted, $cried);

sub EVENT_SPAWN {
	$hunted = $cried = 0;
}

sub EVENT_SAY {
	if ($text =~ /hail/i) {
		quest::say("Argh... The [beasts] are on my tail. They will find me soon... I gave them the [skull] and still they pursue me!");
	}
	elsif ($text =~ /beasts/i) {
		quest::say("Here... No time left... Take this please... My brother [Hyrill] is staying in [Freeport]. Please... Ugh... Must keep moving...");
		quest::summonitem(18010);
		quest::spawn2(12179, 0, 0, -15394, 1067, 18.5, 64);	# a_Splitpaw_assassin.pl: it goes for him
		quest::settimer("flee", 120) unless ($hunted);	# killed, or gone after about two minutes
		$hunted = 1;
	}
	elsif ($text =~ /skull/i) {
		quest::say("The [skull of Wun Toque]! I have found it. And have learned the location of its eyes! But now the [beasts] have it and I must flee...");
	}
	elsif ($text =~ /hyrill|freeport/i) {
		quest::say("There is no time... must keep moving... ugh.");
	}
}

sub EVENT_ATTACK {
	return if ($cried);
	$cried = 1;
	if ($hunted) { quest::say("He has found me! Help meeeeeee!"); }
	else { quest::say("Leave me be! I have friends all over the Commonlands who will avenge me!"); }
}

sub EVENT_TIMER {
	if ($timer eq "flee") {
		quest::stoptimer("flee");
		quest::depop();
	}
}

sub EVENT_DEATH {
	quest::say("Argh... The secrets of Wun Toque shall never be yours! argh... argh...");
}
