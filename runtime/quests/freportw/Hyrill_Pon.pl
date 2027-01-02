# Hyrill Pon, brother of Yiz (Hollow Skull): he reads the torn letter (18010) and sends on to Lynuga.
# The script pack meant to turn away all but the four casters of the reward, and did not (it compared words as numbers); the
# players tell of no refusal: anybody may bring the letter. It also kept whatever else was given: it is handed back.
# (Its quest::givexp does not exist here either: the hand-in stopped there.)
# The standing is the players' (Commons Residents +10, the others +5), the experience that of the pack.

sub EVENT_SAY {
	if ($text =~ /hail/i) {
		quest::say("What do you want?  Leave me be!  Can't a man drown his sorrows in peace!?");
	}
}

sub EVENT_ITEM {
	foreach my $item ($item1, $item2, $item3, $item4) {
		next unless ($item =~ /^[1-9]\d*$/);	# (an empty place is not always 0)
		quest::DeletePendingQuestItem($item);
		if ($item != 18010) { quest::summonitem($item); next; }
		quest::say("Peh! He thinks this old skull he found is a legendary skull of Wun Toque. It is said, a wizard who possesses one is granted power and intelligence far beyond those of his peers. Yiz was searching for the skulls missing ruby eyes. It seems he found the location of the first eye. Hmm.. Lynuga.. Lynuga.. I think I have heard that name before.. Yeah! Now I remember. I met her in the Foreign Quarter of Neria.. um.. Highpass Hold. She was trying to hawk some stolen gems! I think she mumbled something about going home to Grobb. I sure don't have time to track her down.");
		quest::ding();
		quest::exp(1000);
		quest::faction(51, 10);		# Commons Residents
		quest::faction(105, 5);		# Freeport Militia
		quest::faction(184, 5);		# Knights of Truth
		quest::faction(258, 5);		# Priests of Marr
	}
}
