# Hukulk, guild master of the shadow knights of Grobb.
# 1. The note of a new shadow knight (18792): the tunic and the first experience, as in the quest pack this file replaces.
# 2. Hukulk's love: Guard Lumpin's head (12201) and the happy love bracers (12202, on Ratraz) for a helm of Hukulk (3316).
#    Ratraz has a head too (12200): the wrong one.
# The words and the standing of Night Keep (+50) are those the players wrote down. They only say that the three other
# standings move, that there is experience, and "some money": the amounts are ours, small, and no money is given.

sub EVENT_SAY {
	if ($text =~ /hail/i) {
		quest::say("What you want!!  You make fun of [helm of Hukulk]?!!  Me smash you!!  Maybe you come learn ways of Hate and Fear!  You be dark power.  You be Pain. You [want join Nightkeep]?");
	}
	elsif ($text =~ /make deal/i) {
		quest::say("Yooz smart! Yooz go and walks to dark elf city. Yooz finds one whos make Lynuga breaks up wit Hukulk! Maybe first yooz find Lynuga. Find who she visits in dark elf city! Den yooz go and lop off him head! Bash Lynuga too, if she no give me back [happy love bracers]! Me want head of dat home wrecker an' me happy love bracers, den me give yooz helm of Hukulk.");
	}
	elsif ($text =~ /love bracers/i) {
		quest::say("Happy love bracers are mines! Me make dem for Lynuga. Dey all shiny and green like da forests me see in adventures when me young. Dey make Hukulk all warm and happy. Den me give to Lynuga and... and ... and... AND LYNUGA RIP OUT HUKULK HEART! Yooz makes Lynuga give back [happy love bracers]!");
	}
	elsif ($text =~ /helm of hukulk/i) {
		quest::say("Oh! Yooz tink you great enough to wear helm of Hukulk? Me have another just like it. Me make deal with yooz. If yooz want helm den yooz help Hukulk get revenge. Yooz better be strong or yooz useless! So... Yooz [make deal with Hukulk]?");
	}
	elsif ($text =~ /join/i) {
		quest::say("Good.  Hate and Pain.  Innoruuk teach power. I teach power.  Me make you power.  You do what me say.  You no mess up. I no kill you.  We no like dead creature we no own.  Go. kill dem.  Bring four bone chips.  I make you power.");
	}
}

sub EVENT_ITEM {
	my $other = 0;
	if ($itemcount{18792}) {
		quest::DeletePendingQuestItem(18792);
		quest::say("Haaah!! Bow to Hukulk!! Hukulk make you feared.. make you powered! Dark power flow through you! Hate and Fear in your blood! Go to Vergad. He give you first lesson in pain.");
		quest::summonitem(13529);
		quest::exp(100);
	}
	# what was handed in earlier is counted too: the two can be given one after the other
	if ($itemcount{12201} && $itemcount{12202}) {
		quest::DeletePendingQuestItem(12201);
		quest::DeletePendingQuestItem(12202);
		quest::say("Ha! Ha! Who have last laugh now! You do good werk. Now me give you extra helm of Hukulk. Now go away!");
		quest::summonitem(3316);
		quest::faction(292, 50);	# Shadowknights of Night Keep
		quest::faction(66, 5);		# Da Bashers
		quest::faction(128, -5);	# Green Blood Knights
		quest::faction(22, -5);		# Broken Skull Clan
		quest::exp(5000);
	}
	foreach my $item ($item1, $item2, $item3, $item4) {
		next if ($item !~ /^[1-9]\d*$/ || $item == 18792 || $item == 12201 || $item == 12202);
		quest::DeletePendingQuestItem($item);
		quest::summonitem($item);
		$other = 1 if ($item == 12200);
	}
	if ($other) {
		quest::say("No, No, No! I said to bring me the happy love bracers and the troll head of the homewrecker! You not done the right things! Messed up you are!");
	}
}
