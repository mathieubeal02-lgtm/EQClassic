# The assassin Yiz Pon brings on himself (Yiz_Pon.pl): he goes straight for him.
# Scripts have no order "attack this creature": a scratch laid to Yiz Pon's account (1 point, no spell) makes the hatred.

sub EVENT_SPAWN {
	quest::settimer("hunt", 1);
}

sub EVENT_TIMER {
	return unless ($timer eq "hunt");
	quest::stoptimer("hunt");
	my $yiz = $entity_list->GetMobByNpcTypeID(12167);
	$npc->Damage($yiz, 1, 65535) if ($yiz);
}
