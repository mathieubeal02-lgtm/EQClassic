# Lynuga's gem collection: a ruby (10035) for one of three things she took off those who tried to rob her:
# Brutechopper (10080, common), Midnight Mallet (10081, rare), Ivandyr's Hoop (10082, very rare).
# She also knows where Hukulk's bracers went (grobb/Hukulk.pl).
# The words, the rewards and the standing are those the players wrote down; the odds are only told as
# common, rare and ultra rare: 75, 22 and 3 in a hundred are our guess.

sub EVENT_SAY {
	if ($text =~ /hail/i) {
		quest::say("Hrrump?! Who you? $name? What you want with Lynuga? Me am out [collecting]. Leave me be!");
	}
	elsif ($text =~ /bracers/i) {
		quest::say("Happy love bracers! Dem ugly tings! Me gave dem to old flame in Neriak. Him old news now. Me let him keep dem ugly green tings.");
	}
	elsif ($text =~ /collecting/i) {
		quest::say("I collect all sorts of things. Gems be my favorite. Me really like rubies. If you have ruby, give to me! Why you want to know? You want to steal my collection?!?! I squish you if you do!");
	}
}

sub EVENT_ITEM {
	my $rubies = 0;
	foreach my $item ($item1, $item2, $item3, $item4) {
		next unless ($item =~ /^[1-9]\d*$/);	# (an empty place is not always 0)
		# the server keeps what is handed in for the next hand-in: what is dealt with must leave that list
		quest::DeletePendingQuestItem($item);
		if ($item == 10035) { $rubies++; }
		else { quest::summonitem($item); }
	}
	for (my $n = 0; $n < $rubies; $n++) {
		my $draw = int(rand(100));
		quest::say("Mmm. Ruby! Me thanks you! Here take this, me got it off dead someone who try take my collection. Me thinks this valuable thing...");
		quest::summonitem($draw < 75 ? 10080 : $draw < 97 ? 10081 : 10082);
		quest::faction(22, 5);		# Broken Skull Clan
		quest::faction(292, -1);	# Shadowknights of Night Keep
		quest::faction(66, -1);		# Da Bashers
	}
}
